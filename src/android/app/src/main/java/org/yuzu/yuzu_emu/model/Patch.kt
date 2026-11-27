// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: 2023 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

package org.yuzu.yuzu_emu.model

import androidx.annotation.Keep

@Keep
data class Patch(
    var enabled: Boolean,
    val name: String,
    val version: String,
    val type: Int,
    val programId: String,
    val titleId: String,
    val numericVersion: Long = 0,
    val source: Int = 0,
    val editionUpdate: Boolean = false,
    val explicitlyDisabled: Boolean = false
) {
    companion object {
        const val SOURCE_UNKNOWN = 0
        const val SOURCE_NAND = 1
        const val SOURCE_SDMC = 2
        const val SOURCE_EXTERNAL = 3
        const val SOURCE_PACKED = 4
        const val SOURCE_EMBEDDED = 5
    }

    private val initiallyEnabled = enabled

    val embeddedUpdateKey: String?
        get() = if (source == SOURCE_EMBEDDED && PatchType.from(type) == PatchType.Update) {
            "${if (editionUpdate) "Edition" else "Update"}@${numericVersion}"
        } else null

    fun disabledKey(): String? {
        if (enabled) return null
        embeddedUpdateKey?.let { return if (initiallyEnabled || explicitlyDisabled) it else null }
        if (source == SOURCE_EXTERNAL && PatchType.from(type) == PatchType.Update && numericVersion != 0L) {
            return "Update@${numericVersion}"
        }
        return name
    }

    val isRemovable: Boolean
        get() = source != SOURCE_EXTERNAL && source != SOURCE_PACKED && source != SOURCE_EMBEDDED
}

fun List<Patch>.toAddonRows(): List<Patch> {
    val rows = sortedBy { it.name }
    val groups = rows.filter { PatchType.from(it.type) == PatchType.Update && it.enabled && it.embeddedUpdateKey == null }
        .groupBy { it.editionUpdate }
    for (enabled in groups.values) {
        val keep = enabled.find { it.name.contains("(NAND)") || it.name.contains("(SDMC)") }
            ?: enabled.first()
        enabled.forEach { it.enabled = it === keep }
    }
    return rows.distinctBy { it.embeddedUpdateKey ?: "${it.name}|${it.version}|${it.type}" }
}

data class AddonSelection(val disabled: List<String>, val embeddedUpdates: List<String>)

fun List<Patch>.addonSelection() = AddonSelection(mapNotNull { it.disabledKey() },
    mapNotNull { it.embeddedUpdateKey })
