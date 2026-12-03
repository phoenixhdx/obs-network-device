#include "reference-setup-dialog.hpp"

#include "core/device-registry.hpp"
#include "ui/obs-source-helpers.hpp"
#include "ui/refcam-text.hpp"

#include <QColorDialog>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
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
    resize(720, 460);

    auto *root = new QHBoxLayout(this);

    auto *left = new QVBoxLayout();
    m_refList = new QListWidget(this);
    auto *addBtn = new QPushButton(L("RefCam.Setup.Add"), this);
    m_removeBtn = new QPushButton(L("RefCam.Setup.Remove"), this);
    auto *lrow = new QHBoxLayout();
    lrow->addWidget(addBtn);
    lrow->addWidget(m_removeBtn);
    left->addWidget(new QLabel(L("RefCam.Setup.References"), this));
    left->addWidget(m_refList, 1);
    left->addLayout(lrow);
    root->addLayout(left, 1);

    auto *right = new QVBoxLayout();
    auto *form = new QFormLayout();
    m_nameEdit = new QLineEdit(this);
    m_sourceCombo = new QComboBox(this);
    form->addRow(L("RefCam.Setup.Name"), m_nameEdit);
    form->addRow(L("RefCam.Setup.Source"), m_sourceCombo);
    right->addLayout(form);

    auto *hint = new QLabel(L("RefCam.Setup.SourceHint"), this);
    hint->setWordWrap(true);
    hint->setStyleSheet(QStringLiteral("color: #9ca3af;"));
    right->addWidget(hint);

    auto *ptzBox = new QGroupBox(L("RefCam.Setup.Ptzs"), this);
    auto *ptzLayout = new QVBoxLayout(ptzBox);
    m_ptzList = new QListWidget(ptzBox);
    auto *prow = new QHBoxLayout();
    auto *upBtn = new QPushButton(QStringLiteral("▲"), ptzBox);
    auto *downBtn = new QPushButton(QStringLiteral("▼"), ptzBox);
    auto *colorBtn = new QPushButton(L("RefCam.Setup.Color"), ptzBox);
    upBtn->setMaximumWidth(36);
    downBtn->setMaximumWidth(36);
    prow->addWidget(upBtn);
    prow->addWidget(downBtn);
    prow->addWidget(colorBtn);
    prow->addStretch(1);
    ptzLayout->addWidget(m_ptzList, 1);
    ptzLayout->addLayout(prow);
    auto *ptzHint = new QLabel(L("RefCam.Setup.PtzHint"), ptzBox);
    ptzHint->setWordWrap(true);
    ptzHint->setStyleSheet(QStringLiteral("color: #9ca3af;"));
    ptzLayout->addWidget(ptzHint);
    right->addWidget(ptzBox, 1);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    right->addWidget(buttons);
    root->addLayout(right, 2);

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
        m_refList->addItem(r.name);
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
