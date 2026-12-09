#include "ui/hdx-output-dialog.hpp"

#include "core/hdx-client.hpp"
#include "output/hdx-srt-sender.hpp"
#include "ui/refcam-text.hpp"
#include "ui/ui-icons.hpp"

#include <obs.h>

#include <QCheckBox>
#include <QComboBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QSplitter>
#include <QTabWidget>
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
    setWindowTitle(L("Hdx.Title"));
    resize(880, 600);
    setMinimumSize(760, 500);

    auto *root = new QVBoxLayout(this);
    auto *splitter = new QSplitter(Qt::Horizontal, this);

    // --- Left: list of PhoenixHDX units ---
    auto *leftBox = new QGroupBox(L("Hdx.DevicesGroup"), splitter);
    auto *leftLayout = new QVBoxLayout(leftBox);

    auto *leftTop = new QHBoxLayout();
    auto *scanBtn = new QPushButton(ui::makeIcon(ui::IconKind::Search), L("Hdx.ScanMdns"), leftBox);
    scanBtn->setToolTip(L("Hdx.ScanMdnsTip"));
    auto *addBtn = new QPushButton(ui::makeIcon(ui::IconKind::Add), L("Hdx.Add"), leftBox);
    addBtn->setToolTip(L("Hdx.AddTip"));
    auto *remBtn = new QPushButton(ui::makeIcon(ui::IconKind::Trash), L("Hdx.Remove"), leftBox);
    remBtn->setToolTip(L("Hdx.RemoveTip"));
    leftTop->addWidget(scanBtn);
    leftTop->addWidget(addBtn);
    leftTop->addWidget(remBtn);
    leftLayout->addLayout(leftTop);

    m_deviceList = new QListWidget(leftBox);
    leftLayout->addWidget(m_deviceList, 1);

    auto *stopAllBtn = new QPushButton(ui::makeIcon(ui::IconKind::Close), L("Hdx.StopAll"), leftBox);
    stopAllBtn->setToolTip(L("Hdx.StopAllTip"));
    leftLayout->addWidget(stopAllBtn);

    // --- Right: selected HDX configuration, outputs & hardware audio matrix ---
    auto *rightWidget = new QWidget(splitter);
    auto *rightLayout = new QVBoxLayout(rightWidget);
    rightLayout->setContentsMargins(4, 0, 0, 0);

    auto *connBox = new QGroupBox(L("Hdx.ConnGroup"), rightWidget);
    auto *connForm = new QFormLayout(connBox);
    m_nameEdit = new QLineEdit(connBox);
    m_nameEdit->setPlaceholderText(QStringLiteral("Sala A - HDX 7000"));
    m_nameEdit->setToolTip(L("Hdx.NameTip"));
    m_hdxUrl = new QLineEdit(connBox);
    m_hdxUrl->setPlaceholderText(QStringLiteral("192.168.10.200 / http://hdx.local:8080"));
    m_hdxUrl->setToolTip(L("Hdx.UrlTip"));
    m_secret = new QLineEdit(connBox);
    m_secret->setEchoMode(QLineEdit::Password);
    m_secret->setPlaceholderText(QStringLiteral("Admin password / Bearer token"));
    m_secret->setToolTip(L("Hdx.SecretTip"));
    connForm->addRow(L("Hdx.Name"), m_nameEdit);
    connForm->addRow(L("Hdx.Url"), m_hdxUrl);
    connForm->addRow(L("Hdx.Secret"), m_secret);

    auto *connBtns = new QHBoxLayout();
    auto *provisionBtn = new QPushButton(ui::makeIcon(ui::IconKind::Magic), L("Hdx.ProvisionBtn"), connBox);
    provisionBtn->setToolTip(L("Hdx.ProvisionTip"));
    auto *fetchBtn = new QPushButton(ui::makeIcon(ui::IconKind::Refresh), L("Hdx.FetchBtn"), connBox);
    fetchBtn->setToolTip(L("Hdx.FetchTip"));
    m_dvi2ModeBtn = new QPushButton(ui::makeIcon(ui::IconKind::Hdx), L("Hdx.Dvi2ModeBtn"), connBox);
    m_dvi2ModeBtn->setToolTip(L("Hdx.Dvi2ModeTip"));
    connBtns->addWidget(provisionBtn);
    connBtns->addWidget(fetchBtn);
    connBtns->addWidget(m_dvi2ModeBtn);
    connForm->addRow(QString(), connBtns);

    m_statusLabel = new QLabel(L("Hdx.StatusIntro"), connBox);
    m_statusLabel->setWordWrap(true);
    connForm->addRow(m_statusLabel);
    rightLayout->addWidget(connBox);

    auto *tabs = new QTabWidget(rightWidget);

    // Tab 1: SRT Outputs (DVI 1 & DVI 2)
    auto *outTab = new QWidget(tabs);
    auto *outTabLayout = new QVBoxLayout(outTab);
    auto *outBox = new QGroupBox(L("Hdx.OutputsGroup"), outTab);
    auto *outForm = new QFormLayout(outBox);

    m_dvi1Url = new QLineEdit(outBox);
    m_dvi1Url->setPlaceholderText(QStringLiteral("srt://IP:9000?streamid=<key>"));
    m_dvi1Url->setToolTip(L("Hdx.Dvi1UrlTip"));
    m_dvi1Source = new QComboBox(outBox);
    m_dvi1Source->setToolTip(L("Hdx.Dvi1SourceTip"));
    m_dvi1Bitrate = new QSpinBox(outBox);
    m_dvi1Bitrate->setRange(500, 15000);
    m_dvi1Bitrate->setSingleStep(250);
    m_dvi1Bitrate->setSuffix(QStringLiteral(" kbps"));
    m_dvi1Bitrate->setValue(4000);
    m_dvi1Btn = new QPushButton(outBox);

    auto *d1Row = new QHBoxLayout();
    d1Row->addWidget(m_dvi1Bitrate);
    d1Row->addWidget(m_dvi1Btn, 1);
    outForm->addRow(L("Hdx.Dvi1Url"), m_dvi1Url);
    outForm->addRow(L("Hdx.Dvi1Source"), m_dvi1Source);
    outForm->addRow(L("Hdx.Dvi1Control"), d1Row);

    m_dvi2Url = new QLineEdit(outBox);
    m_dvi2Url->setPlaceholderText(QStringLiteral("srt://IP:9000?streamid=dvi2/<key>"));
    m_dvi2Url->setToolTip(L("Hdx.Dvi2UrlTip"));
    m_dvi2Source = new QComboBox(outBox);
    m_dvi2Source->setToolTip(L("Hdx.Dvi2SourceTip"));
    m_dvi2Bitrate = new QSpinBox(outBox);
    m_dvi2Bitrate->setRange(500, 6000);
    m_dvi2Bitrate->setSingleStep(250);
    m_dvi2Bitrate->setSuffix(QStringLiteral(" kbps"));
    m_dvi2Bitrate->setValue(2000);
    m_dvi2Btn = new QPushButton(outBox);

    auto *d2Row = new QHBoxLayout();
    d2Row->addWidget(m_dvi2Bitrate);
    d2Row->addWidget(m_dvi2Btn, 1);
    outForm->addRow(L("Hdx.Dvi2Url"), m_dvi2Url);
    outForm->addRow(L("Hdx.Dvi2Source"), m_dvi2Source);
    outForm->addRow(L("Hdx.Dvi2Control"), d2Row);

    m_latencyMs = new QSpinBox(outBox);
    m_latencyMs->setRange(20, 1000);
    m_latencyMs->setSingleStep(10);
    m_latencyMs->setSuffix(QStringLiteral(" ms"));
    m_latencyMs->setValue(80);
    m_latencyMs->setToolTip(L("Hdx.LatencyTip"));
    m_enableAudio = new QCheckBox(L("Hdx.EnableAudio"), outBox);
    m_enableAudio->setChecked(true);
    m_enableAudio->setToolTip(L("Hdx.EnableAudioTip"));
    outForm->addRow(L("Hdx.Latency"), m_latencyMs);
    outForm->addRow(QString(), m_enableAudio);
    outTabLayout->addWidget(outBox, 1);
    tabs->addTab(outTab, ui::makeIcon(ui::IconKind::Hdx), L("Hdx.TabOutputs"));

    // Tab 2: Hardware Audio Matrix (/api/v1/audio/matrix & PATCH /api/v1/audio)
    auto *audioTab = new QWidget(tabs);
    auto *audioLayout = new QVBoxLayout(audioTab);
    auto *audioIntro = new QLabel(L("Hdx.AudioIntro"), audioTab);
    audioIntro->setWordWrap(true);
    audioLayout->addWidget(audioIntro);

    auto *audioBtnRow = new QHBoxLayout();
    auto *audioReadBtn = new QPushButton(ui::makeIcon(ui::IconKind::Refresh), L("Hdx.AudioReadBtn"), audioTab);
    audioReadBtn->setToolTip(L("Hdx.AudioReadTip"));
    auto *audioPutBtn = new QPushButton(ui::makeIcon(ui::IconKind::Save), L("Hdx.AudioApplyPutBtn"), audioTab);
    audioPutBtn->setToolTip(L("Hdx.AudioApplyPutTip"));
    auto *audioPatchBtn = new QPushButton(ui::makeIcon(ui::IconKind::Check), L("Hdx.AudioApplyPatchBtn"), audioTab);
    audioPatchBtn->setToolTip(L("Hdx.AudioApplyPatchTip"));
    audioBtnRow->addWidget(audioReadBtn);
    audioBtnRow->addWidget(audioPutBtn);
    audioBtnRow->addWidget(audioPatchBtn);
    audioBtnRow->addStretch();
    audioLayout->addLayout(audioBtnRow);

    m_audioMatrixEdit = new QPlainTextEdit(audioTab);
    m_audioMatrixEdit->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_audioMatrixEdit->setPlaceholderText(QStringLiteral("{\n  \"micGain\": 0\n}"));
    audioLayout->addWidget(m_audioMatrixEdit, 1);

    m_audioStatusLabel = new QLabel(audioTab);
    m_audioStatusLabel->setWordWrap(true);
    audioLayout->addWidget(m_audioStatusLabel);
    tabs->addTab(audioTab, ui::makeIcon(ui::IconKind::Audio), L("Hdx.TabAudio"));

    rightLayout->addWidget(tabs, 1);

    splitter->addWidget(leftBox);
    splitter->addWidget(rightWidget);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 2);
    root->addWidget(splitter, 1);

    auto *bottom = new QHBoxLayout();
    auto *helpBtn = new QPushButton(ui::makeIcon(ui::IconKind::Help), L("Hdx.HelpBtn"), this);
    helpBtn->setToolTip(L("Hdx.HelpTip"));
    bottom->addWidget(helpBtn);
    bottom->addStretch();
    auto *closeBtn = new QPushButton(ui::makeIcon(ui::IconKind::Close), L("Hdx.Close"), this);
    bottom->addWidget(closeBtn);
    root->addLayout(bottom);

    refreshObsSourcesCombos();

    connect(helpBtn, &QPushButton::clicked, this, [this]() {
        QMessageBox::information(this, L("Hdx.Title"), L("Hdx.HelpText"));
    });
    connect(audioReadBtn, &QPushButton::clicked, this, &HdxOutputDialog::onReadAudioMatrix);
    connect(audioPutBtn, &QPushButton::clicked, this, [this]() { onApplyAudioMatrix(false); });
    connect(audioPatchBtn, &QPushButton::clicked, this, [this]() { onApplyAudioMatrix(true); });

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
        cb->addItem(L("Hdx.ObsProgram"), QString());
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
    m_dvi1Btn->setText(r1 ? L("Hdx.StopDvi1") : L("Hdx.StartDvi1"));
    m_dvi2Btn->setText(r2 ? L("Hdx.StopDvi2") : L("Hdx.StartDvi2"));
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

void HdxOutputDialog::onReadAudioMatrix()
{
    saveCurrentForm();
    const QJsonObject res = HdxClient::getAudioMatrix(m_hdxUrl->text(), m_secret->text(), 5000);
    if (!res.value(QStringLiteral("ok")).toBool(false)) {
        m_audioStatusLabel->setText(QStringLiteral("Error: %1").arg(res.value(QStringLiteral("error")).toString()));
        return;
    }
    const QJsonObject mat = res.value(QStringLiteral("matrix")).toObject();
    m_audioMatrixEdit->setPlainText(QString::fromUtf8(QJsonDocument(mat).toJson(QJsonDocument::Indented)));
    m_audioStatusLabel->setText(QStringLiteral("OK (/api/v1/audio/matrix)"));
}

void HdxOutputDialog::onApplyAudioMatrix(bool usePatch)
{
    saveCurrentForm();
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(m_audioMatrixEdit->toPlainText().toUtf8(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        m_audioStatusLabel->setText(QStringLiteral("JSON error: %1").arg(pe.errorString()));
        return;
    }
    const QJsonObject res = HdxClient::setAudioMatrix(m_hdxUrl->text(), m_secret->text(), doc.object(), usePatch, 5000);
    if (!res.value(QStringLiteral("ok")).toBool(false)) {
        m_audioStatusLabel->setText(QStringLiteral("Error: %1").arg(res.value(QStringLiteral("error")).toString()));
        return;
    }
    const QJsonObject mat = res.value(QStringLiteral("matrix")).toObject();
    if (!mat.isEmpty()) {
        m_audioMatrixEdit->setPlainText(QString::fromUtf8(QJsonDocument(mat).toJson(QJsonDocument::Indented)));
    }
    m_audioStatusLabel->setText(usePatch ? QStringLiteral("OK (PATCH /api/v1/audio)")
                                         : QStringLiteral("OK (PUT /api/v1/audio/matrix)"));
}

} // namespace netdev
