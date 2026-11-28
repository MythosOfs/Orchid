#pragma once

#include <QCoreApplication>
#include <QStandardItem>
#include <fmt/format.h>

#include "core/file_sys/patch_manager.h"

namespace QtCommon {
enum VersionedRole { VersionedUpdateKey = Qt::UserRole + 32, RequiredUpdate };

inline void SetVersionedUpdate(QStandardItem& item, const FileSys::Patch& patch) {
    item.setData(QString::fromStdString(fmt::format("{}@{}",
                                                    patch.source == FileSys::PatchSource::External
                                                        ? "ExternalUpdate"
                                                    : patch.edition_update ? "Edition"
                                                                           : "EmbeddedUpdate",
                                                    patch.numeric_version)),
                 VersionedUpdateKey);
    item.setData(patch.required_for_start, RequiredUpdate);
    if (patch.required_for_start) {
        item.setText(item.text() +
                     QCoreApplication::translate("ConfigurePerGameAddons", " — Required to start"));
    } else if (patch.enabled) {
        item.setText(item.text() +
                     QCoreApplication::translate("ConfigurePerGameAddons", " — In use"));
    }
    item.setEnabled(!patch.required_for_start || patch.explicitly_disabled);
    item.setCheckState(patch.explicitly_disabled ? Qt::Unchecked : Qt::Checked);
}

inline bool ReadVersionedUpdate(const QStandardItem& item, std::vector<std::string>& managed,
                                std::vector<std::string>& disabled) {
    const auto value = item.data(VersionedUpdateKey);
    if (!value.isValid()) {
        return false;
    }
    const auto& key = managed.emplace_back(value.toString().toStdString());
    if (item.isEnabled() && item.checkState() == Qt::Unchecked) {
        disabled.push_back(key);
    }
    return true;
}
}
