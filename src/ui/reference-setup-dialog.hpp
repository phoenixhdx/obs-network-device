#pragma once

#include "refcam/reference-store.hpp"

#include <QDialog>
#include <QVector>

class QComboBox;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QPushButton;

namespace netdev {

// Create / edit reference cameras: which OBS source is the reference and which PTZs it
// controls (order = button and hotkey number, color = overlay color).
class ReferenceSetupDialog : public QDialog {
    Q_OBJECT

public:
    ReferenceSetupDialog(const QVector<ReferenceCameraConfig> &refs, int currentIndex, QWidget *parent = nullptr);

    QVector<ReferenceCameraConfig> references() const;
    int currentIndex() const { return m_current; }

private:
    void rebuildRefList();
    void loadForm(int index);
    void storeForm();
    void fillPtzList(const ReferenceCameraConfig &ref);
    void onAddReference();
    void onRemoveReference();
    void onMovePtz(int delta);
    void onPickColor();

    QVector<ReferenceCameraConfig> m_refs;
    int m_current = -1;
    bool m_loading = false;

    QListWidget *m_refList = nullptr;
    QLineEdit *m_nameEdit = nullptr;
    QComboBox *m_sourceCombo = nullptr;
    QListWidget *m_ptzList = nullptr;
    QPushButton *m_removeBtn = nullptr;
};

} // namespace netdev
