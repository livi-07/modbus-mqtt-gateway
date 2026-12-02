#include <QCoreApplication>
#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMqttClient>
#include <QMqttTopicName>
#include <QTimer>
#include <QtDebug>
#include <QPair>
#include <QQueue>

#include "modbusclient.h"
#include <QFile>
#include <QJsonArray>
#include <QJsonParseError>
#include <QJsonValue>

// 一台从站需要的信息
struct DeviceConfig
{
    QString id;
    QString host;
    quint16 port = 502;
};

// 整个网关的配置
struct AppConfig
{
    QString brokerHost = "127.0.0.1";
    quint16 brokerPort = 1883;
    QString topicPrefix = "factory";
    quint8  qos = 1;
    bool    retain = true;
    int     pollIntervalMs = 1000;
    QList<DeviceConfig> devices;
};

// 读 JSON 配置；文件缺失或语法错误时返回默认值，不让程序崩
static AppConfig loadConfig(const QString &path)
{
    AppConfig cfg;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        qWarning().noquote() << "读不到配置文件，使用默认值：" << path;
        return cfg;
    }

    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
    if (err.error != QJsonParseError::NoError) {
        qWarning().noquote() << "配置文件 JSON 语法错误：" << err.errorString();
        return cfg;
    }

    const QJsonObject root = doc.object();

    const QJsonObject broker = root.value("broker").toObject();
    cfg.brokerHost = broker.value("host").toString(cfg.brokerHost);
    cfg.brokerPort = quint16(broker.value("port").toInt(cfg.brokerPort));

    cfg.topicPrefix    = root.value("topicPrefix").toString(cfg.topicPrefix);
    cfg.qos            = quint8(root.value("qos").toInt(cfg.qos));
    cfg.retain         = root.value("retain").toBool(cfg.retain);
    cfg.pollIntervalMs = root.value("pollIntervalMs").toInt(cfg.pollIntervalMs);

    for (const QJsonValue &v : root.value("devices").toArray()) {
        const QJsonObject o = v.toObject();
        DeviceConfig d;
        d.id   = o.value("id").toString();
        d.host = o.value("host").toString("127.0.0.1");
        d.port = quint16(o.value("port").toInt(502));
        if (d.id.isEmpty()) {
            qWarning() << "跳过没有 id 的设备项";
            continue;
        }
        cfg.devices.append(d);
    }
    return cfg;
}

int main(int argc, char *argv[])
{

    QCoreApplication app(argc, argv);

    const QString cfgPath = QCoreApplication::applicationDirPath() + "/config.json";
    const AppConfig cfg = loadConfig(cfgPath);
    qInfo().noquote() << "配置：" << cfgPath
                      << "| broker" << (cfg.brokerHost + ":" + QString::number(cfg.brokerPort))
                      << "| 周期" << cfg.pollIntervalMs << "ms"
                      << "| 设备" << cfg.devices.size() << "台";


    // ---------- 1. MQTT 客户端 ----------
    QMqttClient mqtt;
    mqtt.setHostname(cfg.brokerHost);
    mqtt.setPort(cfg.brokerPort);
    mqtt.setClientId("gateway-01");
    mqtt.setKeepAlive(30);

    // 断网缓存：存"主题 + 负载"。必须放在 lambda 外面，才能被多个 lambda 共用
    QQueue<QPair<QString, QByteArray>> cache;
    const int kMaxCache = 1000;        // 上限：长时间断网时别把内存吃光

    // 统一的"试着发一条"出口：返回 true 表示真的发出去了
    // 新数据和补发都走这里，避免两套发布逻辑写出不一致
    auto tryPublish = [&](const QString &topic, const QByteArray &payload) -> bool {
        if (mqtt.state() != QMqttClient::ClientState::Connected)
            return false;              // 没连上，直接判失败
        return mqtt.publish(QMqttTopicName(topic), payload, cfg.qos, cfg.retain) != -1;
    };

    QObject::connect(&mqtt, &QMqttClient::connected, [&] {
        qInfo() << "broker 已连接";

        // 连上后第一件事：把断网期间攒下的按顺序补发
        int sent = 0;
        while (!cache.isEmpty()) {
            const QPair<QString, QByteArray> item = cache.head();   // 只读队头，不出队
            if (!tryPublish(item.first, item.second)) {
                qWarning() << "[补发中断] 剩余" << cache.size() << "条";
                break;                 // 又断了：剩下的留着下次再发
            }
            cache.dequeue();           // 只有发成功才出队，保证不丢
            ++sent;
        }
        if (sent > 0)
            qInfo() << "[补发完成]" << sent << "条，剩余" << cache.size();
    });

    QObject::connect(&mqtt, &QMqttClient::disconnected, [] {
        qWarning() << "broker 断开，等待重连";
    });

    QObject::connect(&mqtt, &QMqttClient::errorChanged, [&mqtt](QMqttClient::ClientError) {
        qWarning() << "MQTT 错误：" << mqtt.error();
    });

    QTimer retry;
    retry.setInterval(3000);
    QObject::connect(&retry, &QTimer::timeout, [&mqtt] {
        if (mqtt.state() == QMqttClient::ClientState::Disconnected)
            mqtt.connectToHost();
    });
    retry.start();

    mqtt.connectToHost();

    // ---------- 2. Modbus 采集 ----------
    QList<ModbusClient *> clients;      // 只为保存指针，父对象会保证它们不被提前析构
    for (const DeviceConfig &d : cfg.devices) {
        auto *client = new ModbusClient(d.id, d.host, d.port, &app);  // ← &app 是关键
        client->setPollInterval(cfg.pollIntervalMs);
        clients.append(client);

        QObject::connect(client, &ModbusClient::sampleReady,
                         [&](const QString &id, double temp, double press) {
                             QJsonObject obj;
                             obj["device"] = id;
                             obj["temp"]   = temp;
                             obj["press"]  = press;
                             obj["ts"]     = QDateTime::currentDateTime().toString(Qt::ISODate);
                             const QByteArray payload = QJsonDocument(obj).toJson(QJsonDocument::Compact);

                             const QString topic = cfg.topicPrefix + "/" + id + "/status";

                             if (tryPublish(topic, payload)) {
                                 qInfo().noquote() << "[已发布]" << topic << payload;
                             } else {
                                 if (cache.size() >= kMaxCache)
                                     cache.dequeue();
                                 cache.enqueue(qMakePair(topic, payload));
                                 qWarning().noquote() << "[已缓存]" << cache.size() << "条｜" << topic;
                             }
                         });

        QObject::connect(client, &ModbusClient::failed,
                         [](const QString &id, const QString &reason) {
                             qWarning().noquote() << "[" << id << "] 失败：" << reason;
                         });

        client->start();
    }
    return app.exec();
}
