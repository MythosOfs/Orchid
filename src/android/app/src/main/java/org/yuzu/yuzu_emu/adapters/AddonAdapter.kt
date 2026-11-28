// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: 2023 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

package org.yuzu.yuzu_emu.adapters

import android.view.LayoutInflater
import android.view.ViewGroup
import org.yuzu.yuzu_emu.R
import org.yuzu.yuzu_emu.databinding.ListItemAddonBinding
import org.yuzu.yuzu_emu.model.Patch
import org.yuzu.yuzu_emu.model.PatchType
import org.yuzu.yuzu_emu.model.AddonViewModel
import org.yuzu.yuzu_emu.viewholder.AbstractViewHolder

class AddonAdapter(val addonViewModel: AddonViewModel) :
    AbstractDiffAdapter<Patch, AddonAdapter.AddonViewHolder>() {
    override fun onCreateViewHolder(parent: ViewGroup, viewType: Int): AddonViewHolder {
        ListItemAddonBinding.inflate(LayoutInflater.from(parent.context), parent, false)
            .also { return AddonViewHolder(it) }
    }

    inner class AddonViewHolder(val binding: ListItemAddonBinding) :
        AbstractViewHolder<Patch>(binding) {
        override fun bind(model: Patch) {
            binding.addonCard.setOnClickListener {
                binding.addonSwitch.performClick()
            }
            binding.title.text = when (model.source) {
                Patch.SOURCE_EMBEDDED -> binding.root.context.getString(R.string.addon_embedded_name, model.name)
                Patch.SOURCE_EXTERNAL -> binding.root.context.getString(R.string.addon_external_name, model.name)
                else -> model.name
            }
            val status = when {
                model.requiredForStart -> R.string.addon_required_to_start
                model.updateKey != null && model.inUse -> R.string.addon_in_use
                else -> null
            }
            binding.version.text = listOfNotNull(model.version.takeIf { it.isNotEmpty() },
                status?.let { binding.root.context.getString(it) }).joinToString(" · ")
            binding.addonSwitch.setOnCheckedChangeListener(null)
            binding.addonSwitch.isEnabled = PatchType.from(model.type) != PatchType.Edition && model.canToggle
            binding.addonCard.isEnabled = binding.addonSwitch.isEnabled
            binding.addonSwitch.isChecked = model.enabled

            binding.addonSwitch.setOnCheckedChangeListener { _, checked ->
                if (PatchType.from(model.type) == PatchType.Update && model.updateKey == null && checked) {
                    addonViewModel.enableOnlyThisUpdate(model)
                    notifyDataSetChanged()
                } else {
                    model.enabled = checked
                    if (model.requiredForStart) {
                        binding.addonSwitch.isEnabled = model.canToggle
                        binding.addonCard.isEnabled = model.canToggle
                    }
                }
            }

            val canDelete = model.isRemovable
            binding.deleteCard.isEnabled = canDelete
            binding.buttonDelete.isEnabled = canDelete
            binding.deleteCard.alpha = if (canDelete) 1f else 0.38f

            if (canDelete) {
                val deleteAction = {
                    addonViewModel.setAddonToDelete(model)
                }
                binding.deleteCard.setOnClickListener { deleteAction() }
                binding.buttonDelete.setOnClickListener { deleteAction() }
            } else {
                binding.deleteCard.setOnClickListener(null)
                binding.buttonDelete.setOnClickListener(null)
            }
        }
    }
}
