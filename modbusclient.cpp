#include "modbusclient.h"

#include <QDateTime>
#include <QTcpSocket>
#include <QTimer>
#include <QtDebug>

ModbusClient::ModbusClient(const QString &deviceId, const QString &host, quint16 port,
                           QObject *parent)
    : QObject(parent)
    , m_id(deviceId)
    , m_host(host)
    , m_port(port)
{
    // 一个从站一条 TCP 连接（Modbus TCP 是长连接，不是一次一连接）
    m_sock = new QTcpSocket(this);

    // 连接建立后立刻开始轮询；断开时清状态
    connect(m_sock, &QTcpSocket::connected,    this, &ModbusClient::onConnected);
    connect(m_sock, &QTcpSocket::disconnected, this, &ModbusClient::onDisconnected);
    connect(m_sock, &QTcpSocket::readyRead,    this, &ModbusClient::onReadyRead);

    // 轮询定时器：每隔 m_pollInterval 触发一次“该发请求了 / 该判超时了”
    m_pollTimer = new QTimer(this);
    connect(m_pollTimer, &QTimer::timeout, this, &ModbusClient::onPollTimeout);
}

void ModbusClient::start()
{
    qInfo() << "[" << m_id << "] 连接" << m_host << ":" << m_port;
    m_sock->connectToHost(m_host, m_port);   // 异步：结果通过 connected / errorOccurred 通知
    m_pollTimer->start(m_pollInterval);      // 定时器先跑起来，连不上的时候也能按节奏重试
}

void ModbusClient::stop()
{
    m_pollTimer->stop();
    m_waiting = false;
    m_sock->abort();
}

void ModbusClient::onDisconnected()
{
    m_waiting = false;
    m_buf.clear();                    // 旧连接的半包残留必须丢掉，否则新连接会解析错位
    emit failed(m_id, "TCP 连接断开");
}

// ============================ 以下 5 个函数由你实现 ============================

void ModbusClient::onConnected()
{
    m_buf.clear();// 连接刚建立：重置状态，立刻采一次，别等第一个定时器周期
    m_waiting   = false;// 1) m_buf.clear(); m_waiting = false; m_missCount = 0;
    m_missCount = 0;// 2) qInfo() 打印一句“已连接”
    qInfo() << "[" << m_id << "] 已连接，开始轮询";
    sendReadRequest(0, 4); // 3) 调用 sendReadRequest(0, 4)
}

void ModbusClient::onPollTimeout()
{
    // A. 检查上一条请求是否仍在等待响应
    if (m_waiting) {

        // 仍在等待，说明一个轮询周期内没有收到响应
        // 连续无响应次数加 1
        ++m_missCount;

        // 连续 3 个轮询周期都没有响应，判定通信失败
        if (m_missCount >= 3) {

            // 取消等待状态，允许后续重新发送请求
            m_waiting = false;

            // 清空连续无响应计数
            m_missCount = 0;

            // 发出失败信号，通知界面或上层程序
            emit failed(m_id, "连续 3 次无响应");
        }

        // 上一条请求仍未结束时，本轮不再发送新请求
        // 这样可以防止请求不断堆积
        return;
    }

    // B. 检查 TCP 连接状态
    if (m_sock->state() != QAbstractSocket::ConnectedState) {

        // 立即终止当前未完成或异常的连接
        m_sock->abort();

        // 重新连接指定 IP 和端口
        // connectToHost() 是异步操作，调用后不会立即连好
        m_sock->connectToHost(m_host, m_port);

        // 本轮只负责重连，不发送 Modbus 请求
        return;
    }

    // C. 当前没有未完成请求，并且 TCP 已连接// 清空之前的无响应计数
    m_missCount = 0;// 发送功能码 03 的读取请求：
    // 从保持寄存器地址 0 开始，读取 4 个寄存器
    sendReadRequest(0, 4);
}

void ModbusClient::sendReadRequest(quint16 startAddr, quint16 count)
{
    ++m_txId;
    QByteArray req;
    req.reserve(12);
    // 组装一帧 Modbus TCP 请求，长度 12 字节，结构：
    req.append(char((m_txId>>8)&0xFF));//   [0-1] 事务号  m_txId（大端，每帧 +1）
    req.append(char(m_txId&0xFF));
    req.append(char(0x00));//   [2-3] 协议号  0x0000
    req.append(char(0x00));
    req.append(char(0x00));//   [4-5] 长度    0x0006（= 单元号 1 + PDU 5）
    req.append(char(0x06));
    req.append(char(0x01));//   [6]   单元号  0x01
    req.append(char(0x03));//   [7]   功能码  0x03
    req.append(char((startAddr >> 8) & 0xFF));//   [8-9] 起始地址（大端）
    req.append(char(startAddr & 0xFF));
    req.append(char((count >> 8) & 0xFF));    // [10-11] 寄存器数量//   [10-11] 寄存器数量（大端）
    req.append(char(count & 0xFF));

    m_sock->write(req);
    m_waiting = true;
    //

}

void ModbusClient::onReadyRead()
{
    m_buf += m_sock->readAll();                 // TCP 是字节流，先攒着

    while (m_buf.size() >= 7) {                 // 至少要有 MBAP 头才能算总长
        const int len   = (quint8(m_buf.at(4)) << 8) | quint8(m_buf.at(5));
        const int total = 6 + len;              // 整帧 = 前 6 字节 + 长度字段的值

        if (m_buf.size() < total)
            break;                              // 没收全，等下一次 readyRead

        // 跳过 7 字节 MBAP（含单元号）；len 里含单元号，所以 PDU 长度是 len-1
        const QByteArray pdu = m_buf.mid(7, len - 1);
        m_buf.remove(0, total);
        handlePdu(pdu);                         // 一次可能处理多帧
    }
}

void ModbusClient::handlePdu(const QByteArray &pdu)
{
    if (pdu.size() < 2)
        return;

    const quint8 fc = quint8(pdu.at(0));

    if (fc & 0x80) {                            // 最高位为 1 = 异常响应
        const quint8 code = quint8(pdu.at(1));
        QString reason;
        switch (code) {
        case 0x01: reason = "非法功能码";   break;
        case 0x02: reason = "非法数据地址"; break;
        case 0x03: reason = "非法数据值";   break;
        case 0x04: reason = "从站故障";     break;
        case 0x06: reason = "从站忙";       break;
        default:   reason = QString("异常码 0x%1").arg(code, 2, 16, QLatin1Char('0'));
        }
        m_waiting = false;
        emit failed(m_id, "Modbus 异常：" + reason);
        return;
    }

    if (fc != 0x03 || pdu.size() < 10) {        // 03 + 字节数 + 8 数据 = 10
        m_waiting = false;
        emit failed(m_id, "响应格式不对");
        return;
    }

    // 寄存器 0、1：从站按 ×10 存储，这里除回来
    const quint16 r0 = (quint8(pdu.at(2)) << 8) | quint8(pdu.at(3));
    const quint16 r1 = (quint8(pdu.at(4)) << 8) | quint8(pdu.at(5));

    m_waiting   = false;
    m_missCount = 0;
    emit sampleReady(m_id, r0 / 10.0, r1 / 10.0);
}

// ============================================================================
