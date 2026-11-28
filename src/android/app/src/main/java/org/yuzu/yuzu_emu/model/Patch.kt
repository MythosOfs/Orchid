// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: 2023 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

package org.yuzu.yuzu_emu.model

import androidx.annotation.Keep

@Keep
data class Patch(
    val inUse: Boolean,
    val name: String,
    val version: String,
    val type: Int,
    val programId: String,
    val titleId: String,
    val numericVersion: Long = 0,
    val source: Int = 0,
    val editionUpdate: Boolean = false,
    val explicitlyDisabled: Boolean = false,
    val requiredForStart: Boolean = false
) {
    companion object {
        const val SOURCE_UNKNOWN = 0
        const val SOURCE_NAND = 1
        const val SOURCE_SDMC = 2
        const val SOURCE_EXTERNAL = 3
        const val SOURCE_PACKED = 4
        const val SOURCE_EMBEDDED = 5
    }

    val updateKey: String?
        get() {
            if (PatchType.from(type) != PatchType.Update) return null
            val prefix = when (source) {
                SOURCE_EMBEDDED -> if (editionUpdate) "Edition" else "EmbeddedUpdate"
                SOURCE_EXTERNAL -> "ExternalUpdate"
                else -> return null
            }
            return "$prefix@$numericVersion"
        }

    val canToggle: Boolean
        get() = !requiredForStart || !enabled

    var enabled = if (updateKey != null) !explicitlyDisabled else inUse
        set(value) {
            if (canToggle) field = value
        }

    fun disabledKey(): String? = if (enabled) null else updateKey ?: name

    val isRemovable: Boolean
        get() = source != SOURCE_EXTERNAL && source != SOURCE_PACKED && source != SOURCE_EMBEDDED
}

fun List<Patch>.toAddonRows(): List<Patch> {
    val rows = sortedBy { it.name }
    val groups = rows.filter { PatchType.from(it.type) == PatchType.Update && it.enabled && it.updateKey == null }
        .groupBy { it.editionUpdate }
    for (enabled in groups.values) {
        val keep = enabled.find { it.name.contains("(NAND)") || it.name.contains("(SDMC)") }
            ?: enabled.first()
        enabled.forEach { it.enabled = it === keep }
    }
    return rows.distinctBy { it.updateKey ?: "${it.name}|${it.version}|${it.type}" }
}

data class AddonSelection(val disabled: List<String>, val managedUpdates: List<String>)

fun List<Patch>.addonSelection() = AddonSelection(mapNotNull { it.disabledKey() },
    mapNotNull { it.updateKey })
