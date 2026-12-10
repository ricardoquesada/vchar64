#pragma once
#include <QDialog>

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
    /** @brief Validates the aggregate cell budget across all maps via `State::canResizeMapsTo()` before accepting. */
    void accept() override;

    Ui::MapPropertiesDialog* ui;

    State* _state;
};
