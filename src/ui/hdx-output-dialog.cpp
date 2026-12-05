#include "ui/hdx-output-dialog.hpp"

#include "core/hdx-client.hpp"
#include "output/hdx-srt-sender.hpp"

#include <QCheckBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

namespace netdev {

HdxOutputDialog::HdxOutputDialog(QWidget *parent) : QDialog(parent)
{
    setWindowTitle(QStringLiteral("Salidas PhoenixHDX (DVI 1 / DVI 2 · SRT)"));
    setMinimumWidth(560);

    const HdxManagerSettings s = HdxOutputManager::instance().settings();
    auto *root = new QVBoxLayout(this);

    auto *connBox = new QGroupBox(QStringLiteral("Equipo PhoenixHDX (API /api/v1/rx)"), this);
    auto *connForm = new QFormLayout(connBox);
    m_hdxUrl = new QLineEdit(s.hdxUrl, this);
    m_hdxUrl->setPlaceholderText(QStringLiteral("ej. 192.168.10.200 o http://hdx.local"));
    m_secret = new QLineEdit(s.passwordOrToken, this);
    m_secret->setEchoMode(QLineEdit::Password);
    m_secret->setPlaceholderText(QStringLiteral("Clave admin o Token Bearer"));
    connForm->addRow(QStringLiteral("IP / URL HDX:"), m_hdxUrl);
    connForm->addRow(QStringLiteral("Clave / Token:"), m_secret);

    auto *connBtns = new QHBoxLayout();
    auto *fetchBtn = new QPushButton(QStringLiteral("Consultar URLs SRT (/api/v1/rx)"), this);
    m_dvi2ModeBtn = new QPushButton(QStringLiteral("Poner DVI 2 en Entrada Secundaria"), this);
    connBtns->addWidget(fetchBtn);
    connBtns->addWidget(m_dvi2ModeBtn);
    connForm->addRow(QString(), connBtns);

    m_statusLabel = new QLabel(
        QStringLiteral("Tip: tambien podes agregar el filtro 'Enviar a PhoenixHDX (DVI 1 / DVI 2)' a cualquier escena o fuente para enviar contenido distinto a cada pantalla."),
        this);
    m_statusLabel->setWordWrap(true);
    connForm->addRow(m_statusLabel);
    root->addWidget(connBox);

    auto *outBox = new QGroupBox(QStringLiteral("Salidas directas de Programa (SRT)"), this);
    auto *outForm = new QFormLayout(outBox);

    m_dvi1Url = new QLineEdit(s.dvi1SrtUrl, this);
    m_dvi1Url->setPlaceholderText(QStringLiteral("srt://IP:9000?streamid=<clave>"));
    m_dvi1Bitrate = new QSpinBox(this);
    m_dvi1Bitrate->setRange(500, 15000);
    m_dvi1Bitrate->setSingleStep(250);
    m_dvi1Bitrate->setSuffix(QStringLiteral(" kbps"));
    m_dvi1Bitrate->setValue(s.dvi1BitrateKbps);
    m_dvi1Btn = new QPushButton(this);

    auto *d1Row = new QHBoxLayout();
    d1Row->addWidget(m_dvi1Bitrate);
    d1Row->addWidget(m_dvi1Btn, 1);
    outForm->addRow(QStringLiteral("DVI 1 URL (1080p + AAC):"), m_dvi1Url);
    outForm->addRow(QStringLiteral("DVI 1 Control:"), d1Row);

    m_dvi2Url = new QLineEdit(s.dvi2SrtUrl, this);
    m_dvi2Url->setPlaceholderText(QStringLiteral("srt://IP:9000?streamid=dvi2/<clave>"));
    m_dvi2Bitrate = new QSpinBox(this);
    m_dvi2Bitrate->setRange(500, 6000);
    m_dvi2Bitrate->setSingleStep(250);
    m_dvi2Bitrate->setSuffix(QStringLiteral(" kbps"));
    m_dvi2Bitrate->setValue(s.dvi2BitrateKbps);
    m_dvi2Btn = new QPushButton(this);

    auto *d2Row = new QHBoxLayout();
    d2Row->addWidget(m_dvi2Bitrate);
    d2Row->addWidget(m_dvi2Btn, 1);
    outForm->addRow(QStringLiteral("DVI 2 URL (720p Baseline 1-ref):"), m_dvi2Url);
    outForm->addRow(QStringLiteral("DVI 2 Control:"), d2Row);

    m_latencyMs = new QSpinBox(this);
    m_latencyMs->setRange(20, 1000);
    m_latencyMs->setSingleStep(10);
    m_latencyMs->setSuffix(QStringLiteral(" ms"));
    m_latencyMs->setValue(s.srtLatencyMs);
    m_enableAudio = new QCheckBox(QStringLiteral("Enviar audio AAC en DVI 1"), this);
    m_enableAudio->setChecked(s.enableAudio);
    outForm->addRow(QStringLiteral("Latencia SRT:"), m_latencyMs);
    outForm->addRow(QString(), m_enableAudio);
    root->addWidget(outBox);

    auto *bottom = new QHBoxLayout();
    bottom->addStretch();
    auto *closeBtn = new QPushButton(QStringLiteral("Cerrar"), this);
    bottom->addWidget(closeBtn);
    root->addLayout(bottom);

    connect(fetchBtn, &QPushButton::clicked, this, &HdxOutputDialog::onFetchFromHdx);
    connect(m_dvi2ModeBtn, &QPushButton::clicked, this, &HdxOutputDialog::onSetDvi2Secondary);
    connect(m_dvi1Btn, &QPushButton::clicked, this, &HdxOutputDialog::onToggleDvi1);
    connect(m_dvi2Btn, &QPushButton::clicked, this, &HdxOutputDialog::onToggleDvi2);
    connect(closeBtn, &QPushButton::clicked, this, [this]() {
        saveFields();
        accept();
    });

    refreshButtons();
}

void HdxOutputDialog::saveFields()
{
    HdxManagerSettings s;
    s.hdxUrl = m_hdxUrl->text().trimmed();
    s.passwordOrToken = m_secret->text().trimmed();
    s.dvi1SrtUrl = m_dvi1Url->text().trimmed();
    s.dvi2SrtUrl = m_dvi2Url->text().trimmed();
    s.dvi1BitrateKbps = m_dvi1Bitrate->value();
    s.dvi2BitrateKbps = m_dvi2Bitrate->value();
    s.srtLatencyMs = m_latencyMs->value();
    s.enableAudio = m_enableAudio->isChecked();
    HdxOutputManager::instance().saveSettings(s);
}

void HdxOutputDialog::refreshButtons()
{
    const bool r1 = HdxOutputManager::instance().isRunning(HdxOutputChannel::Dvi1);
    const bool r2 = HdxOutputManager::instance().isRunning(HdxOutputChannel::Dvi2);
    m_dvi1Btn->setText(r1 ? QStringLiteral("Detener DVI 1") : QStringLiteral("Iniciar DVI 1 (Program -> SRT)"));
    m_dvi2Btn->setText(r2 ? QStringLiteral("Detener DVI 2") : QStringLiteral("Iniciar DVI 2 (Program -> SRT)"));
}

void HdxOutputDialog::onFetchFromHdx()
{
    saveFields();
    const HdxRxInfo info = HdxClient::fetchRxInfo(m_hdxUrl->text(), m_secret->text(), 5000);
    if (!info.ok) {
        m_statusLabel->setText(QStringLiteral("Error: %1").arg(info.error));
        return;
    }
    if (!info.dvi1SrtUrl.isEmpty()) m_dvi1Url->setText(info.dvi1SrtUrl);
    if (!info.dvi2SrtUrl.isEmpty()) m_dvi2Url->setText(info.dvi2SrtUrl);
    m_latencyMs->setValue(info.srtLatencyMs);
    saveFields();

    QString msg = QStringLiteral("HDX conectado (%1) · receptor %2 · DVI 2: %3")
                      .arg(info.baseUrl, info.receiverUp ? QStringLiteral("activo") : QStringLiteral("detenido"),
                           info.dvi2Enabled ? QStringLiteral("habilitado") : info.dvi2Why);
    m_statusLabel->setText(msg);
}

void HdxOutputDialog::onSetDvi2Secondary()
{
    saveFields();
    QString err;
    if (HdxClient::setDvi2Mode(m_hdxUrl->text(), m_secret->text(), QStringLiteral("secundaria"), &err, 5000)) {
        m_statusLabel->setText(QStringLiteral("DVI 2 configurado en modo 'secundaria'."));
        onFetchFromHdx();
    } else {
        m_statusLabel->setText(QStringLiteral("No se pudo cambiar DVI 2: %1").arg(err));
    }
}

void HdxOutputDialog::onToggleDvi1()
{
    saveFields();
    if (HdxOutputManager::instance().isRunning(HdxOutputChannel::Dvi1)) {
        HdxOutputManager::instance().stop(HdxOutputChannel::Dvi1);
    } else {
        HdxOutputConfig cfg;
        cfg.srtUrl = m_dvi1Url->text().trimmed();
        cfg.bitrateKbps = m_dvi1Bitrate->value();
        cfg.srtLatencyMs = m_latencyMs->value();
        cfg.enableAudio = m_enableAudio->isChecked();
        QString err;
        if (!HdxOutputManager::instance().start(HdxOutputChannel::Dvi1, cfg, &err)) {
            QMessageBox::warning(this, QStringLiteral("Error DVI 1"), err);
        }
    }
    refreshButtons();
}

void HdxOutputDialog::onToggleDvi2()
{
    saveFields();
    if (HdxOutputManager::instance().isRunning(HdxOutputChannel::Dvi2)) {
        HdxOutputManager::instance().stop(HdxOutputChannel::Dvi2);
    } else {
        HdxOutputConfig cfg;
        cfg.srtUrl = m_dvi2Url->text().trimmed();
        cfg.bitrateKbps = m_dvi2Bitrate->value();
        cfg.srtLatencyMs = m_latencyMs->value();
        cfg.enableAudio = false;
        QString err;
        if (!HdxOutputManager::instance().start(HdxOutputChannel::Dvi2, cfg, &err)) {
            QMessageBox::warning(this, QStringLiteral("Error DVI 2"), err);
        }
    }
    refreshButtons();
}

} // namespace netdev
