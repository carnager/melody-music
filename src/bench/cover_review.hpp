// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <QStringList>
#include <functional>
#include <vector>
class QWidget;
namespace trackknife::bench {
void reviewFolderImages(QWidget* parent, const std::vector<QStringList>& rows,
                        std::function<void(bool)> done);
}
