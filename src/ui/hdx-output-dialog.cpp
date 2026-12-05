#include "ui/hdx-output-dialog.hpp"

#include "core/hdx-client.hpp"
#include "output/hdx-srt-sender.hpp"

#include <obs.h>

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QSplitter>
#include <QVBoxLayout>

namespace netdev {

namespace {

QStringList listObsScenesAndSources()
{
    QStringList names;
    auto enumCb = [](void *param, obs_source_t *src) -> bool {
        auto *list = static_cast<QStringList *>(param);
        const char *n = obs_source_get_name(src);
        if (n && n[0]) {
            list->append(QString::fromUtf8(n));
        }
        return true;
    };
    obs_enum_scenes(enumCb, &names);
    obs_enum_sources(enumCb, &names);
    names.removeDuplicates();
    return names;
}

} // namespace

HdxOutputDialog::HdxOutputDialog(QWidget *parent, const QString &selectDeviceId) : QDialog(parent)
{
    setWindowTitle(QStringLiteral("Salidas PhoenixHDX (Multi-HDX · DVI 1 / DVI 2 · SRT)"));
    resize(840, 560);
    setMinimumSize(720, 480);

    auto *root = new QVBoxLayout(this);
    auto *splitter = new QSplitter(Qt::Horizontal, this);

    // --- Left: list of PhoenixHDX units ---
    auto *leftBox = new QGroupBox(QStringLiteral("Equipos PhoenixHDX"), splitter);
    auto *leftLayout = new QVBoxLayout(leftBox);

    auto *leftTop = new QHBoxLayout();
    auto *scanBtn = new QPushButton(QStringLiteral("Escanear mDNS"), leftBox);
    auto *addBtn = new QPushButton(QStringLiteral("+ Agregar"), leftBox);
    auto *remBtn = new QPushButton(QStringLiteral("Quitar"), leftBox);
    leftTop->addWidget(scanBtn);
    leftTop->addWidget(addBtn);
    leftTop->addWidget(remBtn);
    leftLayout->addLayout(leftTop);

    m_deviceList = new QListWidget(leftBox);
    leftLayout->addWidget(m_deviceList, 1);

    auto *stopAllBtn = new QPushButton(QStringLiteral("Detener todas las salidas"), leftBox);
    leftLayout->addWidget(stopAllBtn);

    // --- Right: selected HDX configuration & outputs ---
    auto *rightWidget = new QWidget(splitter);
    auto *rightLayout = new QVBoxLayout(rightWidget);
    rightLayout->setContentsMargins(4, 0, 0, 0);

    auto *connBox = new QGroupBox(QStringLiteral("Conexion al equipo seleccionado (/api/v1/rx)"), rightWidget);
    auto *connForm = new QFormLayout(connBox);
    m_nameEdit = new QLineEdit(connBox);
    m_nameEdit->setPlaceholderText(QStringLiteral("ej. Sala A - HDX 7000"));
    m_hdxUrl = new QLineEdit(connBox);
    m_hdxUrl->setPlaceholderText(QStringLiteral("ej. 192.168.10.200 o http://hdx.local:8080"));
    m_secret = new QLineEdit(connBox);
    m_secret->setEchoMode(QLineEdit::Password);
    m_secret->setPlaceholderText(QStringLiteral("Clave admin o Token Bearer"));
    connForm->addRow(QStringLiteral("Nombre:"), m_nameEdit);
    connForm->addRow(QStringLiteral("IP / URL HDX:"), m_hdxUrl);
    connForm->addRow(QStringLiteral("Clave / Token:"), m_secret);

    auto *connBtns = new QHBoxLayout();
    auto *provisionBtn = new QPushButton(QStringLiteral("Aprovisionar todo en OBS (Cam + DVI-In + Audio)"), connBox);
    auto *fetchBtn = new QPushButton(QStringLiteral("Leer URLs SRT"), connBox);
    m_dvi2ModeBtn = new QPushButton(QStringLiteral("DVI 2 -> Secundaria"), connBox);
    connBtns->addWidget(provisionBtn);
    connBtns->addWidget(fetchBtn);
    connBtns->addWidget(m_dvi2ModeBtn);
    connForm->addRow(QString(), connBtns);

    m_statusLabel = new QLabel(
        QStringLiteral("Podes tener multiples equipos HDX activos en simultaneo y enviar Program o una escena/fuente distinta a cada DVI."),
        connBox);
    m_statusLabel->setWordWrap(true);
    connForm->addRow(m_statusLabel);
    rightLayout->addWidget(connBox);

    auto *outBox = new QGroupBox(QStringLiteral("Salidas SRT del equipo (DVI 1 y DVI 2 independientes)"), rightWidget);
    auto *outForm = new QFormLayout(outBox);

    m_dvi1Url = new QLineEdit(outBox);
    m_dvi1Url->setPlaceholderText(QStringLiteral("srt://IP:9000?streamid=<clave>"));
    m_dvi1Source = new QComboBox(outBox);
    m_dvi1Bitrate = new QSpinBox(outBox);
    m_dvi1Bitrate->setRange(500, 15000);
    m_dvi1Bitrate->setSingleStep(250);
    m_dvi1Bitrate->setSuffix(QStringLiteral(" kbps"));
    m_dvi1Bitrate->setValue(4000);
    m_dvi1Btn = new QPushButton(outBox);

    auto *d1Row = new QHBoxLayout();
    d1Row->addWidget(m_dvi1Bitrate);
    d1Row->addWidget(m_dvi1Btn, 1);
    outForm->addRow(QStringLiteral("DVI 1 URL (1080p + AAC):"), m_dvi1Url);
    outForm->addRow(QStringLiteral("DVI 1 Contenido:"), m_dvi1Source);
    outForm->addRow(QStringLiteral("DVI 1 Control:"), d1Row);

    m_dvi2Url = new QLineEdit(outBox);
    m_dvi2Url->setPlaceholderText(QStringLiteral("srt://IP:9000?streamid=dvi2/<clave>"));
    m_dvi2Source = new QComboBox(outBox);
    m_dvi2Bitrate = new QSpinBox(outBox);
    m_dvi2Bitrate->setRange(500, 6000);
    m_dvi2Bitrate->setSingleStep(250);
    m_dvi2Bitrate->setSuffix(QStringLiteral(" kbps"));
    m_dvi2Bitrate->setValue(2000);
    m_dvi2Btn = new QPushButton(outBox);

    auto *d2Row = new QHBoxLayout();
    d2Row->addWidget(m_dvi2Bitrate);
    d2Row->addWidget(m_dvi2Btn, 1);
    outForm->addRow(QStringLiteral("DVI 2 URL (720p Baseline 1-ref):"), m_dvi2Url);
    outForm->addRow(QStringLiteral("DVI 2 Contenido:"), m_dvi2Source);
    outForm->addRow(QStringLiteral("DVI 2 Control:"), d2Row);

    m_latencyMs = new QSpinBox(outBox);
    m_latencyMs->setRange(20, 1000);
    m_latencyMs->setSingleStep(10);
    m_latencyMs->setSuffix(QStringLiteral(" ms"));
    m_latencyMs->setValue(80);
    m_enableAudio = new QCheckBox(QStringLiteral("Enviar audio AAC en DVI 1"), outBox);
    m_enableAudio->setChecked(true);
    outForm->addRow(QStringLiteral("Latencia SRT:"), m_latencyMs);
    outForm->addRow(QString(), m_enableAudio);
    rightLayout->addWidget(outBox, 1);

    splitter->addWidget(leftBox);
    splitter->addWidget(rightWidget);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 2);
    root->addWidget(splitter, 1);

    auto *bottom = new QHBoxLayout();
    bottom->addStretch();
    auto *closeBtn = new QPushButton(QStringLiteral("Cerrar"), this);
    bottom->addWidget(closeBtn);
    root->addLayout(bottom);

    refreshObsSourcesCombos();

    connect(scanBtn, &QPushButton::clicked, this, &HdxOutputDialog::onScanHdx);
    connect(addBtn, &QPushButton::clicked, this, &HdxOutputDialog::onAddManualHdx);
    connect(remBtn, &QPushButton::clicked, this, &HdxOutputDialog::onRemoveHdx);
    connect(stopAllBtn, &QPushButton::clicked, this, [this]() {
        HdxOutputManager::instance().stopAll();
        reloadDeviceList(m_currentDeviceId);
    });
    connect(m_deviceList, &QListWidget::currentRowChanged, this, [this](int row) {
        if (m_loadingForm) return;
        saveCurrentForm();
        if (row >= 0 && m_deviceList->item(row)) {
            loadDeviceIntoForm(m_deviceList->item(row)->data(Qt::UserRole).toString());
        }
    });
    connect(provisionBtn, &QPushButton::clicked, this, [this]() {
        saveCurrentForm();
        if (m_currentDeviceId.isEmpty()) return;
        const QJsonObject res = HdxOutputManager::instance().provisionInObs(m_currentDeviceId);
        if (!res.value(QStringLiteral("ok")).toBool(false)) {
            m_statusLabel->setText(QStringLiteral("Error aprovisionando HDX: %1").arg(res.value(QStringLiteral("error")).toString()));
            return;
        }
        QStringList created;
        for (const QJsonValue v : res.value(QStringLiteral("createdSources")).toArray()) {
            created << v.toString();
        }
        m_statusLabel->setText(QStringLiteral("Aprovisionado en OBS (%1): %2")
                                   .arg(created.size())
                                   .arg(created.join(QStringLiteral(", "))));
        refreshObsSourcesCombos();
        reloadDeviceList(m_currentDeviceId);
    });
    connect(fetchBtn, &QPushButton::clicked, this, &HdxOutputDialog::onFetchFromHdx);
    connect(m_dvi2ModeBtn, &QPushButton::clicked, this, &HdxOutputDialog::onSetDvi2Secondary);
    connect(m_dvi1Btn, &QPushButton::clicked, this, &HdxOutputDialog::onToggleDvi1);
    connect(m_dvi2Btn, &QPushButton::clicked, this, &HdxOutputDialog::onToggleDvi2);
    connect(closeBtn, &QPushButton::clicked, this, [this]() {
        saveCurrentForm();
        accept();
    });

    reloadDeviceList(selectDeviceId);
}

void HdxOutputDialog::refreshObsSourcesCombos()
{
    const QStringList sources = listObsScenesAndSources();
    auto fill = [&](QComboBox *cb) {
        cb->clear();
        cb->addItem(QStringLiteral("(Programa de OBS)"), QString());
        for (const QString &n : sources) {
            cb->addItem(n, n);
        }
    };
    fill(m_dvi1Source);
    fill(m_dvi2Source);
}

void HdxOutputDialog::reloadDeviceList(const QString &selectId)
{
    m_loadingForm = true;
    m_deviceList->clear();
    const QList<HdxDeviceProfile> list = HdxOutputManager::instance().devices();
    int selectRow = -1;
    for (int i = 0; i < list.size(); ++i) {
        const auto &d = list[i];
        const bool r1 = HdxOutputManager::instance().isRunning(d.id, HdxOutputChannel::Dvi1);
        const bool r2 = HdxOutputManager::instance().isRunning(d.id, HdxOutputChannel::Dvi2);
        QStringList tags;
        if (r1) tags << QStringLiteral("DVI1 ON");
        if (r2) tags << QStringLiteral("DVI2 ON");
        const QString label = tags.isEmpty() ? d.name : QStringLiteral("%1 [%2]").arg(d.name, tags.join(QStringLiteral(", ")));
        auto *item = new QListWidgetItem(label, m_deviceList);
        item->setData(Qt::UserRole, d.id);
        if (!selectId.isEmpty() && d.id == selectId) {
            selectRow = i;
        }
    }
    if (selectRow < 0 && !list.isEmpty()) {
        selectRow = 0;
    }
    m_loadingForm = false;

    if (selectRow >= 0) {
        m_deviceList->setCurrentRow(selectRow);
        loadDeviceIntoForm(m_deviceList->item(selectRow)->data(Qt::UserRole).toString());
    } else {
        m_currentDeviceId.clear();
        refreshButtons();
    }
}

void HdxOutputDialog::loadDeviceIntoForm(const QString &deviceId)
{
    m_loadingForm = true;
    m_currentDeviceId = deviceId;
    HdxDeviceProfile d;
    if (HdxOutputManager::instance().findDevice(deviceId, d)) {
        m_nameEdit->setText(d.name);
        m_hdxUrl->setText(d.hdxUrl);
        m_secret->setText(d.passwordOrToken);
        m_dvi1Url->setText(d.dvi1SrtUrl);
        m_dvi1Bitrate->setValue(d.dvi1BitrateKbps);
        const int idx1 = m_dvi1Source->findData(d.dvi1SourceName);
        m_dvi1Source->setCurrentIndex(idx1 >= 0 ? idx1 : 0);

        m_dvi2Url->setText(d.dvi2SrtUrl);
        m_dvi2Bitrate->setValue(d.dvi2BitrateKbps);
        const int idx2 = m_dvi2Source->findData(d.dvi2SourceName);
        m_dvi2Source->setCurrentIndex(idx2 >= 0 ? idx2 : 0);

        m_latencyMs->setValue(d.srtLatencyMs);
        m_enableAudio->setChecked(d.enableAudio);
    }
    m_loadingForm = false;
    refreshButtons();
}

void HdxOutputDialog::saveCurrentForm()
{
    if (m_currentDeviceId.isEmpty() && m_hdxUrl->text().trimmed().isEmpty() && m_dvi1Url->text().trimmed().isEmpty()) {
        return;
    }
    HdxDeviceProfile d;
    d.id = m_currentDeviceId;
    d.name = m_nameEdit->text().trimmed();
    d.hdxUrl = m_hdxUrl->text().trimmed();
    d.passwordOrToken = m_secret->text().trimmed();
    d.dvi1SrtUrl = m_dvi1Url->text().trimmed();
    d.dvi1SourceName = m_dvi1Source->currentData().toString();
    d.dvi1BitrateKbps = m_dvi1Bitrate->value();
    d.dvi2SrtUrl = m_dvi2Url->text().trimmed();
    d.dvi2SourceName = m_dvi2Source->currentData().toString();
    d.dvi2BitrateKbps = m_dvi2Bitrate->value();
    d.srtLatencyMs = m_latencyMs->value();
    d.enableAudio = m_enableAudio->isChecked();
    m_currentDeviceId = HdxOutputManager::instance().upsertDevice(d);
}

void HdxOutputDialog::refreshButtons()
{
    const bool hasDev = !m_currentDeviceId.isEmpty();
    m_dvi1Btn->setEnabled(hasDev || !m_dvi1Url->text().trimmed().isEmpty());
    m_dvi2Btn->setEnabled(hasDev || !m_dvi2Url->text().trimmed().isEmpty());
    const bool r1 = hasDev && HdxOutputManager::instance().isRunning(m_currentDeviceId, HdxOutputChannel::Dvi1);
    const bool r2 = hasDev && HdxOutputManager::instance().isRunning(m_currentDeviceId, HdxOutputChannel::Dvi2);
    m_dvi1Btn->setText(r1 ? QStringLiteral("Detener DVI 1") : QStringLiteral("Iniciar DVI 1 (SRT)"));
    m_dvi2Btn->setText(r2 ? QStringLiteral("Detener DVI 2") : QStringLiteral("Iniciar DVI 2 (SRT)"));
}

void HdxOutputDialog::onScanHdx()
{
    saveCurrentForm();
    m_statusLabel->setText(QStringLiteral("Escaneando equipos PhoenixHDX en la red (_hdx._tcp / _hdxtp._tcp)..."));
    const QList<HdxDiscoveredDevice> found = HdxClient::discover(2000);
    QString lastId = m_currentDeviceId;
    for (const auto &d : found) {
        HdxDeviceProfile existing;
        if (!HdxOutputManager::instance().findDevice(d.baseUrl, existing)) {
            HdxDeviceProfile p;
            p.id = d.id;
            p.name = d.name;
            p.hdxUrl = d.baseUrl;
            lastId = HdxOutputManager::instance().upsertDevice(p);
        } else {
            lastId = existing.id;
        }
    }
    m_statusLabel->setText(QStringLiteral("Escaneo mDNS finalizado: %1 PhoenixHDX encontrado(s).").arg(found.size()));
    reloadDeviceList(lastId);
}

void HdxOutputDialog::onAddManualHdx()
{
    saveCurrentForm();
    bool ok = false;
    const QString host = QInputDialog::getText(this, QStringLiteral("Agregar PhoenixHDX"),
                                               QStringLiteral("IP o URL del equipo PhoenixHDX (ej. 192.168.10.200):"),
                                               QLineEdit::Normal, QString(), &ok);
    if (!ok || host.trimmed().isEmpty()) return;
    HdxDeviceProfile p;
    p.hdxUrl = HdxClient::normalizeBaseUrl(host);
    p.name = host.trimmed();
    const QString id = HdxOutputManager::instance().upsertDevice(p);
    reloadDeviceList(id);
}

void HdxOutputDialog::onRemoveHdx()
{
    if (m_currentDeviceId.isEmpty()) return;
    HdxOutputManager::instance().removeDevice(m_currentDeviceId);
    m_currentDeviceId.clear();
    reloadDeviceList();
}

void HdxOutputDialog::onFetchFromHdx()
{
    saveCurrentForm();
    const HdxRxInfo info = HdxClient::fetchRxInfo(m_hdxUrl->text(), m_secret->text(), 5000);
    if (!info.ok) {
        m_statusLabel->setText(QStringLiteral("Error: %1").arg(info.error));
        return;
    }
    if (!info.dvi1SrtUrl.isEmpty()) m_dvi1Url->setText(info.dvi1SrtUrl);
    if (!info.dvi2SrtUrl.isEmpty()) m_dvi2Url->setText(info.dvi2SrtUrl);
    m_latencyMs->setValue(info.srtLatencyMs);
    saveCurrentForm();

    m_statusLabel->setText(QStringLiteral("HDX conectado (%1) · receptor %2 · DVI 2: %3")
                               .arg(info.baseUrl, info.receiverUp ? QStringLiteral("activo") : QStringLiteral("detenido"),
                                    info.dvi2Enabled ? QStringLiteral("habilitado") : info.dvi2Why));
    reloadDeviceList(m_currentDeviceId);
}

void HdxOutputDialog::onSetDvi2Secondary()
{
    saveCurrentForm();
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
    saveCurrentForm();
    if (m_currentDeviceId.isEmpty()) return;
    if (HdxOutputManager::instance().isRunning(m_currentDeviceId, HdxOutputChannel::Dvi1)) {
        HdxOutputManager::instance().stop(m_currentDeviceId, HdxOutputChannel::Dvi1);
    } else {
        HdxOutputConfig cfg;
        cfg.srtUrl = m_dvi1Url->text().trimmed();
        cfg.sourceName = m_dvi1Source->currentData().toString();
        cfg.bitrateKbps = m_dvi1Bitrate->value();
        cfg.srtLatencyMs = m_latencyMs->value();
        cfg.enableAudio = m_enableAudio->isChecked();
        QString err;
        if (!HdxOutputManager::instance().start(m_currentDeviceId, HdxOutputChannel::Dvi1, cfg, &err)) {
            QMessageBox::warning(this, QStringLiteral("Error DVI 1"), err);
        }
    }
    reloadDeviceList(m_currentDeviceId);
}

void HdxOutputDialog::onToggleDvi2()
{
    saveCurrentForm();
    if (m_currentDeviceId.isEmpty()) return;
    if (HdxOutputManager::instance().isRunning(m_currentDeviceId, HdxOutputChannel::Dvi2)) {
        HdxOutputManager::instance().stop(m_currentDeviceId, HdxOutputChannel::Dvi2);
    } else {
        HdxOutputConfig cfg;
        cfg.srtUrl = m_dvi2Url->text().trimmed();
        cfg.sourceName = m_dvi2Source->currentData().toString();
        cfg.bitrateKbps = m_dvi2Bitrate->value();
        cfg.srtLatencyMs = m_latencyMs->value();
        cfg.enableAudio = false;
        QString err;
        if (!HdxOutputManager::instance().start(m_currentDeviceId, HdxOutputChannel::Dvi2, cfg, &err)) {
            QMessageBox::warning(this, QStringLiteral("Error DVI 2"), err);
        }
    }
    reloadDeviceList(m_currentDeviceId);
}

} // namespace netdev
