/// @file foreground.cc
/// @brief A foreground colour that does not inherit (foreground.h).
// Copyright (c) 2026 Einheit Networks

#include "einheit/cli/render/foreground.h"

#include <memory>
#include <utility>

#include <ftxui/dom/node.hpp>
#include <ftxui/screen/box.hpp>
#include <ftxui/screen/screen.hpp>

namespace einheit::cli::render {
namespace {

// Sets every cell's foreground before the child draws, as FTXUI's own
// colour decorator does, but assigns where FTXUI blends: a Default
// (transparent) colour is written, not mixed into the parent's.
class ForegroundNode : public ftxui::Node {
 public:
  ForegroundNode(ftxui::Element child, ftxui::Color color)
      : ftxui::Node({std::move(child)}), color_(color) {}

  void ComputeRequirement() override {
    ftxui::Node::ComputeRequirement();
    requirement_ = children_[0]->requirement();
  }

  void SetBox(ftxui::Box box) override {
    ftxui::Node::SetBox(box);
    children_[0]->SetBox(box);
  }

  void Render(ftxui::Screen &screen) override {
    for (int y = box_.y_min; y <= box_.y_max; ++y) {
      for (int x = box_.x_min; x <= box_.x_max; ++x) {
        screen.PixelAt(x, y).foreground_color = color_;
      }
    }
    ftxui::Node::Render(screen);
  }

 private:
  ftxui::Color color_;
};

}  // namespace

auto Foreground(ftxui::Color c) -> ftxui::Decorator {
  return [c](ftxui::Element child) -> ftxui::Element {
    return std::make_shared<ForegroundNode>(std::move(child), c);
  };
}

}  // namespace einheit::cli::render
