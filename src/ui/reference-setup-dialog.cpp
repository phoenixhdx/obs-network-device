#include "reference-setup-dialog.hpp"

#include "core/device-registry.hpp"
#include "ui/obs-source-helpers.hpp"
#include "ui/refcam-text.hpp"
#include "ui/ui-icons.hpp"

#include <QColorDialog>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QTabWidget>
#include <QVBoxLayout>

namespace netdev {

namespace {

constexpr int kRoleCameraKey = Qt::UserRole + 1;
constexpr int kRoleFallbackKey = Qt::UserRole + 2;
constexpr int kRoleColor = Qt::UserRole + 3;
constexpr int kRoleExtraSources = Qt::UserRole + 4;
constexpr int kRoleDisplayName = Qt::UserRole + 5;

QIcon colorIcon(const QString &color)
{
    QPixmap pm(14, 14);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setBrush(QColor(color));
    p.setPen(QColor(255, 255, 255, 160));
    p.drawRoundedRect(QRectF(1, 1, 12, 12), 3, 3);
    return QIcon(pm);
}

} // namespace

ReferenceSetupDialog::ReferenceSetupDialog(const QVector<ReferenceCameraConfig> &refs, int currentIndex,
                                           QWidget *parent)
    : QDialog(parent), m_refs(refs)
{
    setWindowTitle(L("RefCam.Setup.Title"));
    setMinimumSize(720, 460);
    resize(820, 520);

    auto *outer = new QVBoxLayout(this);
    outer->setSpacing(10);

    auto *header = new QFrame(this);
    header->setFrameShape(QFrame::StyledPanel);
    header->setStyleSheet(QStringLiteral(
        "QFrame { background-color: #1e293b; border: 1px solid #334155; border-radius: 6px; padding: 6px; }"
        "QLabel { color: #e2e8f0; background: transparent; border: none; }"));
    auto *headerLay = new QVBoxLayout(header);
    headerLay->setContentsMargins(10, 6, 10, 6);
    auto *headerLbl = new QLabel(
        QStringLiteral("<b>Relación Cámara de Referencia (Kandao 360°) ↔ Cámaras PTZ</b><br>"
                       "Elegí a la izquierda tu cámara de referencia y configurá en las pestañas de la derecha "
                       "su fuente de video y qué cámaras PTZ deben apuntar cuando hacés clic o detecta voz/rostro."),
        header);
    headerLbl->setWordWrap(true);
    headerLay->addWidget(headerLbl);
    outer->addWidget(header);

    auto *root = new QHBoxLayout();
    root->setSpacing(12);

    // Columna izquierda: lista de camaras de referencia
    auto *leftBox = new QGroupBox(L("RefCam.Setup.References"), this);
    auto *left = new QVBoxLayout(leftBox);
    left->setSpacing(8);
    m_refList = new QListWidget(leftBox);
    m_refList->setMinimumWidth(210);
    m_refList->setToolTip(QStringLiteral("Lista de cámaras de referencia configuradas (ej. Kandao 360° panorámica)."));

    auto *addBtn = new QPushButton(ui::makeIcon(ui::IconKind::Add), L("RefCam.Setup.Add"), leftBox);
    addBtn->setToolTip(QStringLiteral("Agrega una nueva cámara de referencia para vincularla con tus PTZ."));
    m_removeBtn = new QPushButton(ui::makeIcon(ui::IconKind::Trash), L("RefCam.Setup.Remove"), leftBox);
    m_removeBtn->setToolTip(QStringLiteral("Elimina la cámara de referencia seleccionada."));

    auto *lrow = new QHBoxLayout();
    lrow->setSpacing(6);
    lrow->addWidget(addBtn);
    lrow->addWidget(m_removeBtn);
    left->addWidget(m_refList, 1);
    left->addLayout(lrow);
    root->addWidget(leftBox, 1);

    // Columna derecha: pestañas ordenadas (1. Origen / 2. PTZs vinculadas)
    auto *right = new QVBoxLayout();
    right->setSpacing(8);

    auto *tabs = new QTabWidget(this);

    // Tab 1: Origen de referencia
    auto *originTab = new QWidget(tabs);
    auto *originLay = new QVBoxLayout(originTab);
    originLay->setSpacing(10);
    auto *form = new QFormLayout();
    form->setSpacing(8);
    m_nameEdit = new QLineEdit(originTab);
    m_nameEdit->setToolTip(QStringLiteral("Nombre visible de esta cámara de referencia (ej. Kandao 360° Sala)."));
    m_sourceCombo = new QComboBox(originTab);
    m_sourceCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_sourceCombo->setMinimumContentsLength(24);
    m_sourceCombo->setToolTip(QStringLiteral("Fuente de video de OBS usada como vista panorámica/referencia."));
    form->addRow(L("RefCam.Setup.Name"), m_nameEdit);
    form->addRow(L("RefCam.Setup.Source"), m_sourceCombo);
    originLay->addLayout(form);

    auto *hint = new QLabel(L("RefCam.Setup.SourceHint"), originTab);
    hint->setWordWrap(true);
    hint->setStyleSheet(QStringLiteral("color: #9ca3af;"));
    originLay->addWidget(hint);
    originLay->addStretch(1);
    tabs->addTab(originTab, ui::makeIcon(ui::IconKind::Panorama), QStringLiteral("1. Cámara de Referencia"));

    // Tab 2: PTZs vinculadas
    auto *ptzTab = new QWidget(tabs);
    auto *ptzLayout = new QVBoxLayout(ptzTab);
    ptzLayout->setSpacing(8);
    m_ptzList = new QListWidget(ptzTab);
    m_ptzList->setToolTip(QStringLiteral(
        "Tildá las cámaras PTZ que van a responder a clics, seguimiento de rostro y dirección de voz (DOA) "
        "desde esta cámara de referencia."));

    auto *prow = new QHBoxLayout();
    prow->setSpacing(6);
    auto *upBtn = new QPushButton(ui::makeIcon(ui::IconKind::Up), QStringLiteral("Subir"), ptzTab);
    upBtn->setToolTip(QStringLiteral("Sube la prioridad de la PTZ seleccionada (la primera se usa por defecto)."));
    auto *downBtn = new QPushButton(ui::makeIcon(ui::IconKind::Down), QStringLiteral("Bajar"), ptzTab);
    downBtn->setToolTip(QStringLiteral("Baja la prioridad de la PTZ seleccionada."));
    auto *colorBtn = new QPushButton(ui::makeIcon(ui::IconKind::Color), L("RefCam.Setup.Color"), ptzTab);
    colorBtn->setToolTip(QStringLiteral("Cambia el color de los marcadores y zonas de esta PTZ sobre la referencia."));
    prow->addWidget(upBtn);
    prow->addWidget(downBtn);
    prow->addWidget(colorBtn);
    prow->addStretch(1);

    ptzLayout->addWidget(m_ptzList, 1);
    ptzLayout->addLayout(prow);
    auto *ptzHint = new QLabel(L("RefCam.Setup.PtzHint"), ptzTab);
    ptzHint->setWordWrap(true);
    ptzHint->setStyleSheet(QStringLiteral("color: #9ca3af;"));
    ptzLayout->addWidget(ptzHint);
    tabs->addTab(ptzTab, ui::makeIcon(ui::IconKind::Ptz), QStringLiteral("2. Cámaras PTZ Vinculadas"));

    right->addWidget(tabs, 1);
    root->addLayout(right, 2);
    outer->addLayout(root, 1);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    if (QPushButton *okB = buttons->button(QDialogButtonBox::Ok)) {
        okB->setIcon(ui::makeIcon(ui::IconKind::Check));
        okB->setToolTip(QStringLiteral("Guarda la relación entre la cámara de referencia y las PTZ."));
    }
    if (QPushButton *canB = buttons->button(QDialogButtonBox::Cancel)) {
        canB->setIcon(ui::makeIcon(ui::IconKind::Close));
        canB->setToolTip(QStringLiteral("Descarta los cambios y cierra la ventana."));
    }
    outer->addWidget(buttons);

    for (const ObsVideoSourceInfo &s : listObsVideoSources()) {
        m_sourceCombo->addItem(QStringLiteral("%1  [%2]").arg(s.name, s.kind), s.uuid);
        m_sourceCombo->setItemData(m_sourceCombo->count() - 1, s.name, Qt::UserRole + 1);
        m_sourceCombo->setItemData(m_sourceCombo->count() - 1, s.kind, Qt::UserRole + 2);
    }

    connect(addBtn, &QPushButton::clicked, this, &ReferenceSetupDialog::onAddReference);
    connect(m_removeBtn, &QPushButton::clicked, this, &ReferenceSetupDialog::onRemoveReference);
    connect(upBtn, &QPushButton::clicked, this, [this]() { onMovePtz(-1); });
    connect(downBtn, &QPushButton::clicked, this, [this]() { onMovePtz(1); });
    connect(colorBtn, &QPushButton::clicked, this, &ReferenceSetupDialog::onPickColor);
    connect(m_refList, &QListWidget::currentRowChanged, this, [this](int row) {
        if (m_loading) {
            return;
        }
        storeForm();
        loadForm(row);
    });
    connect(m_nameEdit, &QLineEdit::textEdited, this, [this](const QString &t) {
        if (m_current >= 0 && m_refList->item(m_current)) {
            m_refList->item(m_current)->setText(t);
        }
    });
    connect(buttons, &QDialogButtonBox::accepted, this, [this]() {
        storeForm();
        accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    if (m_refs.isEmpty()) {
        onAddReference();
    } else {
        rebuildRefList();
        m_loading = true;
        m_refList->setCurrentRow(std::clamp(currentIndex, 0, static_cast<int>(m_refs.size()) - 1));
        m_loading = false;
        loadForm(m_refList->currentRow());
    }
}

void ReferenceSetupDialog::rebuildRefList()
{
    m_loading = true;
    m_refList->clear();
    for (const ReferenceCameraConfig &r : m_refs) {
        auto *it = new QListWidgetItem(ui::makeIcon(ui::IconKind::Panorama), r.name, m_refList);
        it->setToolTip(QStringLiteral("%1 (%2 PTZ vinculadas)").arg(r.sourceName).arg(r.ptzs.size()));
    }
    m_loading = false;
    m_removeBtn->setEnabled(!m_refs.isEmpty());
}

void ReferenceSetupDialog::fillPtzList(const ReferenceCameraConfig &ref)
{
    m_ptzList->clear();
    QStringList seen;
    const auto addItem = [this, &seen](const ReferencePtzLink &l, bool checked, bool online) {
        auto *item = new QListWidgetItem(
            colorIcon(l.color),
            online ? l.displayName : QStringLiteral("%1  (%2)").arg(l.displayName, L("RefCam.Offline")), m_ptzList);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
        item->setData(kRoleCameraKey, l.cameraKey);
        item->setData(kRoleFallbackKey, l.fallbackHostKey);
        item->setData(kRoleColor, l.color);
        item->setData(kRoleExtraSources, l.extraSourceUuids);
        item->setData(kRoleDisplayName, l.displayName);
        seen << l.cameraKey;
    };
    const QVector<PtzCameraEntry> cams = DeviceRegistry::instance().cameras();
    const auto isOnline = [&cams](const ReferencePtzLink &l) {
        for (const PtzCameraEntry &c : cams) {
            if (c.cameraKey == l.cameraKey || (!l.fallbackHostKey.isEmpty() && c.fallbackHostKey == l.fallbackHostKey)) {
                return true;
            }
        }
        return false;
    };
    for (const ReferencePtzLink &l : ref.ptzs) {
        addItem(l, true, isOnline(l));
    }
    int colorIdx = static_cast<int>(ref.ptzs.size());
    for (const PtzCameraEntry &c : cams) {
        if (seen.contains(c.cameraKey)) {
            continue;
        }
        bool known = false;
        for (const ReferencePtzLink &l : ref.ptzs) {
            known = known || (!l.fallbackHostKey.isEmpty() && l.fallbackHostKey == c.fallbackHostKey);
        }
        if (known) {
            continue;
        }
        ReferencePtzLink l;
        l.cameraKey = c.cameraKey;
        l.fallbackHostKey = c.fallbackHostKey;
        l.displayName = c.sourceName.isEmpty() ? c.deviceName : c.sourceName;
        l.color = ReferenceStore::defaultColor(colorIdx++);
        addItem(l, false, true);
    }
}

void ReferenceSetupDialog::loadForm(int index)
{
    m_current = index;
    const bool valid = index >= 0 && index < m_refs.size();
    m_nameEdit->setEnabled(valid);
    m_sourceCombo->setEnabled(valid);
    m_ptzList->setEnabled(valid);
    if (!valid) {
        m_nameEdit->clear();
        m_ptzList->clear();
        return;
    }
    const ReferenceCameraConfig &r = m_refs.at(index);
    m_nameEdit->setText(r.name);
    const QString uuid = resolveObsSourceUuid(r.sourceUuid, r.sourceName);
    int idx = uuid.isEmpty() ? -1 : m_sourceCombo->findData(uuid);
    for (int i = m_sourceCombo->count() - 1; i >= 0; --i) {
        if (m_sourceCombo->itemData(i, Qt::UserRole + 3).toBool()) {
            m_sourceCombo->removeItem(i); // previous "missing" placeholder
        }
    }
    if (idx < 0 && !r.sourceName.isEmpty()) {
        m_sourceCombo->addItem(QStringLiteral("%1  (%2)").arg(r.sourceName, L("RefCam.Missing")), r.sourceUuid);
        m_sourceCombo->setItemData(m_sourceCombo->count() - 1, r.sourceName, Qt::UserRole + 1);
        m_sourceCombo->setItemData(m_sourceCombo->count() - 1, r.sourceKind, Qt::UserRole + 2);
        m_sourceCombo->setItemData(m_sourceCombo->count() - 1, true, Qt::UserRole + 3);
        idx = m_sourceCombo->count() - 1;
    }
    m_sourceCombo->setCurrentIndex(idx);
    fillPtzList(r);
}

void ReferenceSetupDialog::storeForm()
{
    if (m_current < 0 || m_current >= m_refs.size()) {
        return;
    }
    ReferenceCameraConfig &r = m_refs[m_current];
    r.name = m_nameEdit->text().trimmed().isEmpty() ? L("RefCam.Setup.DefaultName") : m_nameEdit->text().trimmed();
    if (m_sourceCombo->currentIndex() >= 0) {
        r.sourceUuid = m_sourceCombo->currentData().toString();
        r.sourceName = m_sourceCombo->currentData(Qt::UserRole + 1).toString();
        r.sourceKind = m_sourceCombo->currentData(Qt::UserRole + 2).toString();
    }
    QVector<ReferencePtzLink> links;
    for (int i = 0; i < m_ptzList->count(); ++i) {
        const QListWidgetItem *it = m_ptzList->item(i);
        if (it->checkState() != Qt::Checked) {
            continue;
        }
        ReferencePtzLink l;
        l.cameraKey = it->data(kRoleCameraKey).toString();
        l.fallbackHostKey = it->data(kRoleFallbackKey).toString();
        l.color = it->data(kRoleColor).toString();
        l.extraSourceUuids = it->data(kRoleExtraSources).toStringList();
        l.displayName = it->data(kRoleDisplayName).toString();
        links.push_back(l);
    }
    r.ptzs = links;
    r.selectedPtz = std::clamp(r.selectedPtz, 0, std::max(0, static_cast<int>(links.size()) - 1));
    if (m_refList->item(m_current)) {
        m_refList->item(m_current)->setText(r.name);
    }
}

void ReferenceSetupDialog::onAddReference()
{
    storeForm();
    ReferenceCameraConfig r;
    r.id = ReferenceStore::newReferenceId();
    r.name = L("RefCam.Setup.DefaultName");
    if (m_sourceCombo->count() > 0) {
        r.sourceUuid = m_sourceCombo->itemData(0).toString();
        r.sourceName = m_sourceCombo->itemData(0, Qt::UserRole + 1).toString();
        r.sourceKind = m_sourceCombo->itemData(0, Qt::UserRole + 2).toString();
    }
    m_refs.push_back(r);
    rebuildRefList();
    m_loading = true;
    m_refList->setCurrentRow(static_cast<int>(m_refs.size()) - 1);
    m_loading = false;
    loadForm(static_cast<int>(m_refs.size()) - 1);
}

void ReferenceSetupDialog::onRemoveReference()
{
    if (m_current < 0 || m_current >= m_refs.size()) {
        return;
    }
    m_refs.removeAt(m_current);
    rebuildRefList();
    const int next = std::min(m_current, static_cast<int>(m_refs.size()) - 1);
    m_loading = true;
    m_refList->setCurrentRow(next);
    m_loading = false;
    loadForm(next);
}

void ReferenceSetupDialog::onMovePtz(int delta)
{
    const int row = m_ptzList->currentRow();
    const int to = row + delta;
    if (row < 0 || to < 0 || to >= m_ptzList->count()) {
        return;
    }
    QListWidgetItem *it = m_ptzList->takeItem(row);
    m_ptzList->insertItem(to, it);
    m_ptzList->setCurrentRow(to);
}

void ReferenceSetupDialog::onPickColor()
{
    QListWidgetItem *it = m_ptzList->currentItem();
    if (!it) {
        return;
    }
    const QColor c = QColorDialog::getColor(QColor(it->data(kRoleColor).toString()), this);
    if (c.isValid()) {
        it->setData(kRoleColor, c.name());
        it->setIcon(colorIcon(c.name()));
    }
}

QVector<ReferenceCameraConfig> ReferenceSetupDialog::references() const
{
    return m_refs;
}

} // namespace netdev
