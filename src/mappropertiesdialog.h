#pragma once
#include <array>

#include <QDialog>

class QCheckBox;
class QComboBox;
class QSpinBox;
class State;

namespace Ui {
class MapPropertiesDialog;
}

class MapPropertiesDialog : public QDialog {
    Q_OBJECT

public:
    explicit MapPropertiesDialog(State* state, QWidget* parent = nullptr);
    virtual ~MapPropertiesDialog() override;

private:
    /** @brief Validates map dimensions, per-map `$D021`–`$D024` override, and Flexi-Grid settings before accepting. */
    void accept() override;

    Ui::MapPropertiesDialog* ui;

    State* _state;
    QCheckBox* _resizeCurrentOnlyCheck = nullptr;
    QCheckBox* _colorOverrideCheck = nullptr;
    std::array<QComboBox*, 4> _overridePenCombos { nullptr, nullptr, nullptr, nullptr };
    QCheckBox* _flexiGridCheck = nullptr;
    QSpinBox* _flexiRoomWSpin = nullptr;
    QSpinBox* _flexiRoomHSpin = nullptr;
    QCheckBox* _flexiShowIndicesCheck = nullptr;
};
