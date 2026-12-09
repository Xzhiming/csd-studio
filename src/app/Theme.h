#pragma once

#include <QApplication>
#include <QPalette>
#include <QStyleFactory>

namespace csdstudio::app {

inline void applyCocosStudioDarkTheme(QApplication& app) {
    app.setStyle(QStyleFactory::create(QStringLiteral("Fusion")));

    QPalette pal;
    pal.setColor(QPalette::Window, QColor(43, 45, 48));
    pal.setColor(QPalette::WindowText, QColor(212, 216, 224));
    pal.setColor(QPalette::Base, QColor(30, 31, 35));
    pal.setColor(QPalette::AlternateBase, QColor(38, 40, 46));
    pal.setColor(QPalette::ToolTipBase, QColor(50, 53, 60));
    pal.setColor(QPalette::ToolTipText, QColor(225, 228, 235));
    pal.setColor(QPalette::Text, QColor(215, 218, 224));
    pal.setColor(QPalette::Button, QColor(53, 56, 63));
    pal.setColor(QPalette::ButtonText, QColor(215, 218, 224));
    pal.setColor(QPalette::BrightText, Qt::red);
    pal.setColor(QPalette::Highlight, QColor(45, 95, 175));
    pal.setColor(QPalette::HighlightedText, Qt::white);
    app.setPalette(pal);

    app.setStyleSheet(QStringLiteral(R"(
        QMainWindow {
            background: #232529;
        }
        QMainWindow::separator {
            background: #191a1d;
            width: 3px;
            height: 3px;
        }
        QMainWindow::separator:hover {
            background: #3d6cb9;
        }
        QDockWidget {
            color: #d7dae0;
            font-weight: 600;
            titlebar-close-icon: url(none);
        }
        QDockWidget::title {
            background: #33363e;
            padding: 5px 8px;
            border-top: 1px solid #434752;
            border-bottom: 1px solid #1c1d21;
        }
        QToolBar {
            background: #2f3138;
            border-bottom: 1px solid #1b1c20;
            spacing: 4px;
            padding: 3px 6px;
        }
        QToolButton {
            background: #3a3d46;
            border: 1px solid #4a4e59;
            border-radius: 3px;
            padding: 3px 8px;
            color: #d7dae0;
        }
        QToolButton:hover {
            border-color: #5c9dff;
            background: #434752;
        }
        QToolButton:checked {
            background: #2e599e;
            border-color: #6ca6ff;
            color: #ffffff;
        }
        QTabBar::tab {
            background: #292b31;
            color: #9da3ae;
            border-right: 1px solid #1c1d21;
            border-bottom: 1px solid #1c1d21;
            padding: 5px 12px;
            min-width: 90px;
        }
        QTabBar::tab:selected {
            background: #363942;
            color: #ffffff;
            border-top: 2px solid #4f8cff;
        }
        QTabBar::tab:hover:!selected {
            background: #30333a;
            color: #d7dae0;
        }
        QTreeView, QTreeWidget, QListWidget {
            background: #1e2024;
            border: 1px solid #32353d;
            outline: 0;
        }
        QTreeView::item, QTreeWidget::item {
            height: 22px;
        }
        QTreeView::item:selected, QTreeWidget::item:selected, QListWidget::item:selected {
            background: #2b5494;
            color: #ffffff;
        }
        QGroupBox {
            background: #282a30;
            border: 1px solid #3a3d46;
            border-radius: 4px;
            margin-top: 8px;
            padding-top: 8px;
            font-weight: 600;
            color: #c5cad3;
        }
        QGroupBox::title {
            subcontrol-origin: margin;
            left: 8px;
            padding: 0 4px;
        }
        QLineEdit, QSpinBox, QDoubleSpinBox, QComboBox, QPlainTextEdit {
            background: #1b1c20;
            border: 1px solid #3d4049;
            border-radius: 3px;
            padding: 2px 5px;
            color: #e1e4ea;
            min-height: 19px;
        }
        QLineEdit:focus, QSpinBox:focus, QDoubleSpinBox:focus, QComboBox:focus, QPlainTextEdit:focus {
            border-color: #4f8cff;
        }
        QPushButton {
            background: #3a3d46;
            border: 1px solid #4b4f5b;
            border-radius: 3px;
            padding: 2px 8px;
            color: #dfe2e8;
        }
        QPushButton:hover {
            border-color: #5c9dff;
            background: #444854;
        }
        QStatusBar {
            background: #27292f;
            border-top: 1px solid #18191c;
            color: #9ea4b0;
        }
        QLabel#mutedLabel {
            color: #9da3ae;
        }
    )"));
}

} // namespace csdstudio::app
