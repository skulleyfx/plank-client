#include "brokerlayout.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>

namespace BrokerLayout {

QStringList Layout::allHosts() const
{
    QStringList result;
    for (const Item& item : items) {
        if (item.isFolder) {
            result.append(item.hosts);
        }
        else {
            result.append(item.id);
        }
    }
    return result;
}

int Layout::indexOfItem(const QString& id, bool folder) const
{
    for (int i = 0; i < items.size(); ++i) {
        if (items[i].isFolder == folder && items[i].id == id) {
            return i;
        }
    }
    return -1;
}

QString Layout::folderOf(const QString& hostId) const
{
    for (const Item& item : items) {
        if (item.isFolder && item.hosts.contains(hostId)) {
            return item.id;
        }
    }
    return QString();
}

QString cleanFolderName(const QString& name)
{
    QString clean = name.simplified().left(MaximumFolderNameLength).trimmed();
    return clean.isEmpty() ? QStringLiteral("Folder") : clean;
}

Layout parse(const QByteArray& json)
{
    Layout layout;
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(json, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        return layout;
    }
    const QJsonObject root = document.object();
    if (root.value(QStringLiteral("version")).toInt(0) != 1 || !root.value(QStringLiteral("items")).isArray()) {
        return layout;
    }
    for (const QJsonValue& value : root.value(QStringLiteral("items")).toArray()) {
        Item item;
        if (value.isString()) {
            item.id = value.toString();
        }
        else if (value.isObject()) {
            const QJsonObject object = value.toObject();
            item.isFolder = true;
            item.id = object.value(QStringLiteral("id")).toString();
            item.name = cleanFolderName(object.value(QStringLiteral("folder")).toString());
            const QJsonValue hosts = object.value(QStringLiteral("hosts"));
            if (!hosts.isArray()) {
                continue;
            }
            for (const QJsonValue& host : hosts.toArray()) {
                if (host.isString() && !host.toString().isEmpty()) {
                    item.hosts.append(host.toString());
                }
            }
        }
        else {
            continue;
        }
        if (item.id.isEmpty()) {
            continue;
        }
        layout.items.append(item);
    }
    normalize(layout);
    return layout;
}

QByteArray toJson(const Layout& layout)
{
    QJsonArray items;
    for (const Item& item : layout.items) {
        if (item.isFolder) {
            QJsonObject object;
            object.insert(QStringLiteral("folder"), item.name);
            object.insert(QStringLiteral("id"), item.id);
            object.insert(QStringLiteral("hosts"), QJsonArray::fromStringList(item.hosts));
            items.append(object);
        }
        else {
            items.append(item.id);
        }
    }
    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("items"), items);
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

void normalize(Layout& layout)
{
    QSet<QString> seenHosts;
    QSet<QString> seenFolders;
    QVector<Item> result;
    for (Item item : layout.items) {
        if (!item.isFolder) {
            if (!seenHosts.contains(item.id)) {
                seenHosts.insert(item.id);
                result.append(item);
            }
            continue;
        }
        if (seenFolders.contains(item.id)) {
            // Duplicate folder id: its members fall through as plain hosts.
            item.id.clear();
        }
        else {
            seenFolders.insert(item.id);
        }
        QStringList members;
        for (const QString& host : item.hosts) {
            if (!seenHosts.contains(host)) {
                seenHosts.insert(host);
                members.append(host);
            }
        }
        if (members.size() >= 2 && !item.id.isEmpty()) {
            item.hosts = members;
            result.append(item);
        }
        else {
            for (const QString& host : members) {
                Item plain;
                plain.id = host;
                result.append(plain);
            }
        }
    }
    layout.items = result;
}

Layout merge(const Layout& saved, const QStringList& liveHostIds)
{
    const QSet<QString> live = QSet<QString>(liveHostIds.begin(), liveHostIds.end());
    Layout result;
    QSet<QString> placed;
    for (const Item& item : saved.items) {
        Item copy = item;
        if (item.isFolder) {
            copy.hosts.clear();
            for (const QString& host : item.hosts) {
                if (live.contains(host) && !placed.contains(host)) {
                    placed.insert(host);
                    copy.hosts.append(host);
                }
            }
        }
        else if (!live.contains(item.id) || placed.contains(item.id)) {
            continue;
        }
        else {
            placed.insert(item.id);
        }
        result.items.append(copy);
    }
    for (const QString& host : liveHostIds) {
        if (!placed.contains(host)) {
            placed.insert(host);
            Item item;
            item.id = host;
            result.items.append(item);
        }
    }
    normalize(result);
    return result;
}

bool moveTopLevel(Layout& layout, const QString& itemId, bool isFolder, int toIndex)
{
    const int from = layout.indexOfItem(itemId, isFolder);
    if (from < 0) {
        return false;
    }
    toIndex = qBound(0, toIndex, layout.items.size() - 1);
    if (toIndex == from) {
        return false;
    }
    layout.items.move(from, toIndex);
    return true;
}

bool moveInFolder(Layout& layout, const QString& folderId, const QString& hostId, int toIndex)
{
    const int f = layout.indexOfFolder(folderId);
    if (f < 0) {
        return false;
    }
    QStringList& hosts = layout.items[f].hosts;
    const int from = hosts.indexOf(hostId);
    if (from < 0) {
        return false;
    }
    toIndex = qBound(0, toIndex, hosts.size() - 1);
    if (toIndex == from) {
        return false;
    }
    hosts.move(from, toIndex);
    return true;
}

bool createFolder(Layout& layout, const QString& draggedHostId, const QString& targetHostId,
                  const QString& newFolderId, const QString& name)
{
    if (draggedHostId == targetHostId || newFolderId.isEmpty() || layout.indexOfFolder(newFolderId) >= 0) {
        return false;
    }
    const int dragged = layout.indexOfItem(draggedHostId, false);
    const int target = layout.indexOfItem(targetHostId, false);
    if (dragged < 0 || target < 0) {
        return false;
    }
    Item folder;
    folder.isFolder = true;
    folder.id = newFolderId;
    folder.name = cleanFolderName(name);
    folder.hosts = QStringList {targetHostId, draggedHostId};
    layout.items[target] = folder;
    layout.items.remove(dragged);
    return true;
}

bool addToFolder(Layout& layout, const QString& hostId, const QString& folderId)
{
    if (layout.indexOfFolder(folderId) < 0 || layout.folderOf(hostId) == folderId) {
        return false;
    }
    const int top = layout.indexOfItem(hostId, false);
    const QString from = layout.folderOf(hostId);
    if (top < 0 && from.isEmpty()) {
        return false;
    }
    if (top >= 0) {
        layout.items.remove(top);
    }
    else {
        layout.items[layout.indexOfFolder(from)].hosts.removeAll(hostId);
    }
    layout.items[layout.indexOfFolder(folderId)].hosts.append(hostId);
    // The source folder may be down to one member.
    normalize(layout);
    return true;
}

bool removeFromFolder(Layout& layout, const QString& hostId)
{
    const QString folderId = layout.folderOf(hostId);
    if (folderId.isEmpty()) {
        return false;
    }
    const int f = layout.indexOfFolder(folderId);
    layout.items[f].hosts.removeAll(hostId);
    Item plain;
    plain.id = hostId;
    layout.items.insert(f + 1, plain);
    normalize(layout);
    return true;
}

bool removeFolder(Layout& layout, const QString& folderId)
{
    const int f = layout.indexOfFolder(folderId);
    if (f < 0) {
        return false;
    }
    const QStringList hosts = layout.items[f].hosts;
    layout.items.remove(f);
    for (int i = 0; i < hosts.size(); ++i) {
        Item plain;
        plain.id = hosts[i];
        layout.items.insert(f + i, plain);
    }
    return true;
}

bool renameFolder(Layout& layout, const QString& folderId, const QString& name)
{
    const int f = layout.indexOfFolder(folderId);
    if (f < 0) {
        return false;
    }
    layout.items[f].name = cleanFolderName(name);
    return true;
}

}
