// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <cstddef>
#include <span>
#include <unordered_map>
#include <vector>

#include "common/common_types.h"

namespace Shader::Optimization {

template <typename Node>
class StronglyConnectedComponents {
public:
    template <typename NextChild, typename OnComponent>
    void Visit(Node root, NextChild&& next_child, OnComponent&& on_component) {
        if (infos.contains(root)) {
            return;
        }
        Enter(root);
        while (!frames.empty()) {
            Frame& frame{frames.back()};
            const Node node{frame.node};
            Node child{};
            bool descend{};
            while (next_child(node, frame.cursor, child)) {
                const auto found{infos.find(child)};
                if (found == infos.end()) {
                    descend = true;
                    break;
                }
                if (found->second.on_stack) {
                    Info& info{infos.at(node)};
                    info.lowlink = (std::min)(info.lowlink, found->second.index);
                }
            }
            if (descend) {
                Enter(child);
                continue;
            }
            frames.pop_back();
            const Info done{infos.at(node)};
            if (done.lowlink == done.index) {
                component.clear();
                Node member{};
                do {
                    member = stack.back();
                    stack.pop_back();
                    infos.at(member).on_stack = false;
                    component.push_back(member);
                } while (member != node);
                on_component(std::span<const Node>{component});
            }
            if (!frames.empty()) {
                Info& parent{infos.at(frames.back().node)};
                parent.lowlink = (std::min)(parent.lowlink, done.lowlink);
            }
        }
    }

    [[nodiscard]] size_t MaxDepth() const noexcept {
        return max_depth;
    }

private:
    struct Info {
        u32 index;
        u32 lowlink;
        bool on_stack;
    };
    struct Frame {
        Node node;
        size_t cursor;
    };

    void Enter(Node node) {
        const u32 index{next_index++};
        infos.emplace(node, Info{index, index, true});
        stack.push_back(node);
        frames.push_back(Frame{node, 0});
        max_depth = (std::max)(max_depth, frames.size());
    }

    std::unordered_map<Node, Info> infos;
    std::vector<Node> stack;
    std::vector<Frame> frames;
    std::vector<Node> component;
    u32 next_index{};
    size_t max_depth{};
};

}
