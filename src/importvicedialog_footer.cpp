/****************************************************************************
Copyright 2026 Ricardo Quesada

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
****************************************************************************/

// Import-plan footer summary, compatibility validation, and final result
// packaging for `ImportVICEDialog` (`vchar64_ui`).

#include "importvicedialog.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <QCheckBox>
#include <QComboBox>
#include <QFileInfo>
#include <QLabel>
#include <QLatin1Char>
#include <QPushButton>
#include <QRadioButton>
#include <QRect>
#include <QSignalBlocker>
#include <QSize>
#include <QString>
#include <QStringList>

#include "core/result.h"
#include "state.h"
#include "vice/vicemerge.h"
#include "vice/viceripper.h"
#include "vice/viceripsession.h"
#include "vice/vicesnapshot.h"

void ImportVICEDialog::updateFooterSummaryAndButtons()
{
    const State* const preview_state = _session.previewState();
    const vchar64::vice::ViceRipConfig& config = _session.config();
    const bool is_bitmap = config.pictureRipMode;
    const bool is_tile_table = !is_bitmap && (config.tilesetMode != vchar64::vice::ViceTilesetMode::kStandard1x1);
    const bool has_explicit_tile_or_char_colors = !is_bitmap
        && (config.foregroundColorMode == static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE)
            || config.foregroundColorMode == static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR_DEF));
    const bool has_materials = !is_bitmap && (config.charMaterialsRamAddress >= 0);
    if (_activeState.isNull()) {
        _targetCurrentProjectRadio->setEnabled(false);
        if (_targetCurrentProjectRadio->isChecked()) {
            const QSignalBlocker block_new(_targetNewProjectRadio);
            const QSignalBlocker block_cur(_targetCurrentProjectRadio);
            _targetNewProjectRadio->setChecked(true);
        }
    }
    const bool is_current_project = (selectedTarget() == ViceImportTarget::kCurrentProject);

    const std::optional<QRect> effective_crop = _session.effectiveMapCropRect();
    const QSize full_map_size = (preview_state != nullptr) ? preview_state->getMapSize() : config.mapSize;
    const QSize effective_map_size = effective_crop.has_value() ? effective_crop->size() : full_map_size;
    const QString map_dim_text = QStringLiteral("%1x%2").arg(effective_map_size.width()).arg(effective_map_size.height());
    const QString plan_map_dim_text = effective_crop.has_value()
        ? tr("%1 (cropped from %2x%3)").arg(map_dim_text).arg(full_map_size.width()).arg(full_map_size.height())
        : map_dim_text;

    const std::vector<uint16_t> extra_charsets = _session.effectiveExtraCharsetAddresses();
    const int total_charsets = is_bitmap ? 1 : (1 + static_cast<int>(extra_charsets.size()));
    const bool show_charset_merge_mode = is_current_project
        && !is_bitmap
        && (_activeState != nullptr && _activeState->supportsCharsetBanks());

    if (is_bitmap) {
        _footerCharsetCheck->setText(tr("Bitmap (1,000)"));
    } else if (total_charsets > 1) {
        _footerCharsetCheck->setText(tr("Charsets (%1)").arg(total_charsets));
    } else {
        _footerCharsetCheck->setText(tr("Charset"));
    }
    _charsetMergeModeCombo->setVisible(show_charset_merge_mode);
    _footerMapCheck->setText(tr("Map (%1)").arg(map_dim_text));
    _mapMergeModeCombo->setVisible(is_current_project);

    vchar64::ViceMergeCompatibility compat;
    QString capacity_error;
    if (is_current_project && _activeState != nullptr && _validVICEFile && preview_state != nullptr) {
        vchar64::ViceMergeSelection probe;
        probe.importCharset = true;
        probe.charsetMode = static_cast<vchar64::ViceCharsetMergeMode>(_charsetMergeModeCombo->currentData().toInt());
        probe.importTileset = true;
        probe.importMaterials = true;
        probe.importMap = true;
        probe.mapMode = static_cast<vchar64::ViceMapMergeMode>(_mapMergeModeCombo->currentData().toInt());
        probe.importVicColors = true;

        // Build a lightweight metadata-only payload instead of deep-copying
        // charset/map buffers or re-ripping extra banks at 60 Hz during drags.
        vchar64::ViceMergePayload meta_payload;
        meta_payload.isBitmapSource = preview_state->isBitmapMode();
        meta_payload.characterMode = preview_state->characterMode();
        meta_payload.tileProperties = preview_state->getTileProperties();
        compat = vchar64::CheckViceMergeCompatibility(*_activeState, meta_payload);

        const bool show_tileset_in_merge = is_tile_table
            || has_explicit_tile_or_char_colors
            || (!compat.canMergeMap && compat.canMergeMapIfTilesetImported);
        _footerCharsetCheck->setEnabled(compat.canMergeCharset);
        _footerTilesetCheck->setVisible(show_tileset_in_merge);
        _footerTilesetCheck->setEnabled(compat.canMergeTileset && show_tileset_in_merge);
        _footerTilesetCheck->setText(is_tile_table ? tr("Tileset") : tr("Tileset (1x1)"));
        _footerMaterialsCheck->setVisible(has_materials);
        _footerMaterialsCheck->setEnabled(compat.canMergeMaterials && has_materials);
        const bool map_ok = compat.canMergeMap
            || (_footerTilesetCheck->isEnabled() && _footerTilesetCheck->isChecked() && compat.canMergeMapIfTilesetImported);
        _footerMapCheck->setEnabled(map_ok);
        _footerVicColorsCheck->setEnabled(compat.canMergeVicColors);
        _footerVicColorsCheck->setText(compat.vicColorsBgOnly ? tr("BG ($D021)") : tr("Colors"));

        if (_footerCharsetCheck->isEnabled() && _footerCharsetCheck->isChecked()) {
            const vchar64::Result<void> capacity = vchar64::CheckViceMergeBankCapacity(
                *_activeState,
                static_cast<int>(extra_charsets.size()),
                probe);
            if (!capacity.isOk()) {
                capacity_error = capacity.error().detail;
            }
        }
        if (capacity_error.isEmpty() && _footerMapCheck->isEnabled() && _footerMapCheck->isChecked()) {
            const vchar64::Result<void> map_capacity = vchar64::CheckViceMergeMapCapacity(
                *_activeState,
                effective_map_size,
                probe.mapMode);
            if (!map_capacity.isOk()) {
                capacity_error = map_capacity.error().detail;
            }
        }

        const bool show_incompat = !compat.incompatibilityReason.isEmpty()
            && !(!compat.canMergeMap && map_ok);
        QString footer_notice;
        if (!capacity_error.isEmpty()) {
            footer_notice = capacity_error;
        } else if (show_incompat) {
            footer_notice = compat.incompatibilityReason;
        }
        if (!compat.compatibilityWarning.isEmpty()) {
            if (!footer_notice.isEmpty()) {
                footer_notice.append(QLatin1Char(' '));
            }
            footer_notice.append(compat.compatibilityWarning);
        }
        _incompatibilityLabel->setText(footer_notice);
        _incompatibilityLabel->setVisible(!footer_notice.isEmpty());
    } else {
        const bool show_tileset_in_new = is_tile_table || has_explicit_tile_or_char_colors;
        _footerCharsetCheck->setEnabled(_validVICEFile);
        _footerTilesetCheck->setVisible(show_tileset_in_new);
        _footerTilesetCheck->setEnabled(_validVICEFile && show_tileset_in_new);
        _footerTilesetCheck->setText(is_tile_table ? tr("Tileset") : tr("Tileset (1x1)"));
        _footerMaterialsCheck->setVisible(has_materials);
        _footerMaterialsCheck->setEnabled(_validVICEFile && has_materials);
        _footerMapCheck->setEnabled(
            _validVICEFile
            && (!is_bitmap || _footerCharsetCheck->isChecked())
            && (!is_tile_table || _footerTilesetCheck->isChecked()));
        _footerVicColorsCheck->setEnabled(_validVICEFile);
        _footerVicColorsCheck->setText(tr("Colors"));
        _incompatibilityLabel->clear();
        _incompatibilityLabel->setVisible(false);
    }

    _charsetMergeModeCombo->setEnabled(
        show_charset_merge_mode && _footerCharsetCheck->isEnabled() && _footerCharsetCheck->isChecked());
    _mapMergeModeCombo->setEnabled(_footerMapCheck->isEnabled() && _footerMapCheck->isChecked());
    _importBtn->setText(is_current_project ? tr("Import into Project") : tr("Import as New Project"));

    if (!_validVICEFile || preview_state == nullptr) {
        _actionPlanLabel->setText(tr("Plan: Open a valid VICE snapshot (.vsf) to import."));
        _importBtn->setEnabled(false);
        return;
    }

    const bool want_charset = _footerCharsetCheck->isEnabled() && _footerCharsetCheck->isChecked();
    const bool want_tileset = _footerTilesetCheck->isEnabled() && _footerTilesetCheck->isChecked();
    const bool want_materials = _footerMaterialsCheck->isEnabled() && _footerMaterialsCheck->isChecked();
    const bool want_map = _footerMapCheck->isEnabled() && _footerMapCheck->isChecked();
    const bool want_vic_colors = _footerVicColorsCheck->isEnabled() && _footerVicColorsCheck->isChecked();

    QStringList items;
    if (!is_current_project) {
        if (want_charset) {
            if (is_bitmap) {
                items.append(tr("Bitmap"));
            } else if (total_charsets > 1) {
                items.append(tr("%1 Charset Banks").arg(total_charsets));
            } else {
                items.append(tr("Charset"));
            }
        }
        if (want_tileset) {
            const State::TileProperties tile_properties = preview_state->getTileProperties();
            items.append(tr("Tileset (%1x %2x%3)").arg(preview_state->maxTiles()).arg(tile_properties.size.width()).arg(tile_properties.size.height()));
        }
        if (want_materials) {
            items.append(tr("Materials"));
        }
        if (want_map) {
            items.append(tr("Map (%1)").arg(plan_map_dim_text));
        }
        if (want_vic_colors) {
            items.append(tr("VIC Colors"));
        }
        if (items.isEmpty()) {
            _actionPlanLabel->setText(tr("Plan: Select at least one asset to create a new project."));
            _importBtn->setEnabled(false);
        } else {
            _actionPlanLabel->setText(tr("Plan: Create new project with %1.").arg(items.join(QStringLiteral(", "))));
            _importBtn->setEnabled(true);
        }
        return;
    }

    const vchar64::ViceCharsetMergeMode charset_mode = static_cast<vchar64::ViceCharsetMergeMode>(_charsetMergeModeCombo->currentData().toInt());
    const bool adds_primary_bank = want_charset && (charset_mode == vchar64::ViceCharsetMergeMode::kAddNewBank);
    if (want_charset) {
        if (adds_primary_bank) {
            items.append(total_charsets > 1
                    ? tr("add %1 Charset Banks").arg(total_charsets)
                    : tr("add new Charset Bank"));
        } else if (!extra_charsets.empty()) {
            items.append(tr("replace Charset + add %1 Bank(s)").arg(extra_charsets.size()));
        } else {
            items.append(tr("replace Charset"));
        }
    }
    if (want_tileset) {
        const State::TileProperties tile_properties = preview_state->getTileProperties();
        items.append(tr("replace Tileset (%1x %2x%3)").arg(preview_state->maxTiles()).arg(tile_properties.size.width()).arg(tile_properties.size.height()));
    }
    if (want_materials) {
        items.append(tr("replace Materials"));
    }
    if (want_map) {
        const vchar64::ViceMapMergeMode mode = static_cast<vchar64::ViceMapMergeMode>(_mapMergeModeCombo->currentData().toInt());
        if (adds_primary_bank) {
            items.append(mode == vchar64::ViceMapMergeMode::kReplaceActiveMap
                    ? tr("replace active map (%1, bound to new bank)").arg(plan_map_dim_text)
                    : tr("add %1 map tab (bound to new bank)").arg(plan_map_dim_text));
        } else {
            items.append(mode == vchar64::ViceMapMergeMode::kReplaceActiveMap
                    ? tr("replace active map (%1)").arg(plan_map_dim_text)
                    : tr("add %1 map tab").arg(plan_map_dim_text));
        }
    }
    if (want_vic_colors) {
        items.append(compat.vicColorsBgOnly ? tr("update $D021") : tr("update VIC colors"));
    }

    if (!capacity_error.isEmpty()) {
        _actionPlanLabel->setText(tr("Plan: %1").arg(capacity_error));
        _importBtn->setEnabled(false);
        return;
    }
    if (items.isEmpty()) {
        _actionPlanLabel->setText(tr("Plan: Select at least one compatible asset to merge."));
        _importBtn->setEnabled(false);
        return;
    }
    const QString doc_name = QStringLiteral("\"%1\"").arg(_activeDocumentTitle.isEmpty() ? tr("(untitled)") : _activeDocumentTitle);
    _actionPlanLabel->setText(tr("Plan: %1 into %2 (1 Undo step).").arg(items.join(QStringLiteral(", ")), doc_name));
    _importBtn->setEnabled(true);
}

QString ImportVICEDialog::defaultSnapshotAssetPrefix() const
{
    const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snapshot = _session.snapshot();
    if (snapshot && snapshot->isLiveCapture()) {
        return tr("VICE Live");
    }
    return QFileInfo(_filepath).baseName();
}

vchar64::Result<void> ImportVICEDialog::finalizeAcceptedResult()
{
    _finalizedImportedState.reset();
    _finalizedMergePayload = vchar64::ViceMergePayload { };
    _finalizedMergeSelection = vchar64::ViceMergeSelection { };

    if (!_validVICEFile || _session.previewState() == nullptr) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::InvalidDimensions,
            tr("No synchronized VICE snapshot preview is available to import."));
    }

    const QString default_map_name = defaultSnapshotAssetPrefix();

    vchar64::ViceMergeSelection selection;
    selection.importCharset = _footerCharsetCheck->isEnabled() && _footerCharsetCheck->isChecked();
    selection.charsetMode = static_cast<vchar64::ViceCharsetMergeMode>(_charsetMergeModeCombo->currentData().toInt());
    selection.importTileset = _footerTilesetCheck->isEnabled() && _footerTilesetCheck->isChecked();
    selection.importMaterials = _footerMaterialsCheck->isEnabled() && _footerMaterialsCheck->isChecked();
    selection.importMap = _footerMapCheck->isEnabled() && _footerMapCheck->isChecked();
    selection.mapMode = static_cast<vchar64::ViceMapMergeMode>(_mapMergeModeCombo->currentData().toInt());
    selection.newMapName = default_map_name;
    selection.importVicColors = _footerVicColorsCheck->isEnabled() && _footerVicColorsCheck->isChecked();

    if (selectedTarget() == ViceImportTarget::kNewProject) {
        vchar64::Result<std::unique_ptr<State>> finalized = _session.buildFinalizedNewProjectState(selection);
        if (!finalized.isOk()) {
            return vchar64::Result<void>::err(finalized.error().code, finalized.error().detail);
        }
        _finalizedImportedState = std::move(finalized.value());
        return vchar64::Result<void>::ok();
    }

    if (_activeState.isNull()) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::InvalidDimensions,
            tr("The target document is no longer open."));
    }

    vchar64::ViceMergePayload staged_payload = _session.buildFinalizedMergePayload(selection, default_map_name);
    if (selection.importCharset) {
        const vchar64::Result<void> bank_capacity = vchar64::CheckViceMergeBankCapacity(
            *_activeState,
            staged_payload,
            selection);
        if (!bank_capacity.isOk()) {
            return bank_capacity;
        }
    }
    if (selection.importMap) {
        const vchar64::Result<void> map_capacity = vchar64::CheckViceMergeMapCapacity(
            *_activeState,
            staged_payload.mapSize,
            selection.mapMode);
        if (!map_capacity.isOk()) {
            return map_capacity;
        }
    }
    _finalizedMergePayload = std::move(staged_payload);
    _finalizedMergeSelection = std::move(selection);
    return vchar64::Result<void>::ok();
}
