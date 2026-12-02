#ifndef MODBUSCLIENT_H
#define MODBUSCLIENT_H

#include <QByteArray>
#include <QDateTime>
#include <QObject>
#include <QString>

class QTcpSocket;
class QTimer;

// 一台 Modbus TCP 从站的采集客户端（一台对应一个连接、一个定时器）
// 职责：按固定周期发 03 功能码请求 → 收响应 → 解析出温度和压力 → 发出 sampleReady
class ModbusClient : public QObject
{
    Q_OBJECT

public:
    // deviceId：设备名，如 "line1"；host/port：从站地址
    ModbusClient(const QString &deviceId, const QString &host, quint16 port,
                 QObject *parent = nullptr);

    void setPollInterval(int ms) { m_pollInterval = ms; }  // 采集周期，默认 1000ms
    void start();                                           // 发起连接，连上后自动开始轮询
    void stop();                                            // 停止轮询并断开

signals:
    // 采集成功：温度、压力（已换算成工程值）
    void sampleReady(const QString &deviceId, double temperature, double pressure);

    // 采集失败：reason 写清是超时、连接断、还是 Modbus 异常码
    void failed(const QString &deviceId, const QString &reason);

private:
    void onConnected();       // TODO 由你实现
    void onDisconnected();    // 我写好
    void onPollTimeout();     // TODO 由你实现
    void onReadyRead();       // TODO 由你实现
    void sendReadRequest(quint16 startAddr, quint16 count);  // TODO 由你实现
    void handlePdu(const QByteArray &pdu);                   // TODO 由你实现

    QString      m_id;            // 设备名
    QString      m_host;          // 从站 IP
    quint16      m_port = 502;    // 从站端口
    int          m_pollInterval = 1000;

    QTcpSocket  *m_sock      = nullptr;   // 与从站的 TCP 连接
    QTimer      *m_pollTimer = nullptr;   // 周期触发采集
    QByteArray   m_buf;                   // 接收缓冲：TCP 会拆包/粘包，必须自己拼
    quint16      m_txId      = 0;         // 事务号，每发一帧 +1，用来对上响应
    bool         m_waiting   = false;     // 是否已发出请求、还没收到响应
    int          m_missCount = 0;         // 连续超时次数
};

#endif // MODBUSCLIENT_H
