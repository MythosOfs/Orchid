#pragma once

#include <QStandardItem>
#include <fmt/format.h>

#include "core/file_sys/patch_manager.h"

namespace QtCommon {
enum EmbeddedRole { EmbeddedKey = Qt::UserRole + 32, InitiallyEnabled, ExplicitlyDisabled };

inline void SetEmbeddedUpdate(QStandardItem& item, const FileSys::Patch& patch) {
    item.setData(QString::fromStdString(fmt::format(
                     "{}@{}", patch.edition_update ? "Edition" : "Update", patch.numeric_version)),
                 EmbeddedKey);
    item.setData(patch.enabled, InitiallyEnabled);
    item.setData(patch.explicitly_disabled, ExplicitlyDisabled);
    item.setCheckState(patch.enabled ? Qt::Checked : Qt::Unchecked);
}

inline bool ReadEmbeddedUpdate(const QStandardItem& item, std::vector<std::string>& managed,
                               std::vector<std::string>& disabled) {
    const auto value = item.data(EmbeddedKey);
    if (!value.isValid()) {
        return false;
    }
    const auto& key = managed.emplace_back(value.toString().toStdString());
    if (item.checkState() == Qt::Unchecked &&
        (item.data(InitiallyEnabled).toBool() || item.data(ExplicitlyDisabled).toBool())) {
        disabled.push_back(key);
    }
    return true;
}
}
