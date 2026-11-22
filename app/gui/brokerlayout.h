#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>

// Per-user arrangement of the remote access workstation tiles: an ordered list
// of workstations and folders (a folder holds two or more workstations, one
// level deep). Pure value logic with no UI or settings access, so it can be
// unit tested; BrokerController stores the JSON in QSettings.
//
// JSON: {"version":1,"items":["hostId",{"folder":"name","id":"uuid","hosts":["hostId",...]}]}
namespace BrokerLayout {

struct Item {
    bool isFolder = false;
    // Workstation id, or the folder's own id.
    QString id;
    // Folder only.
    QString name;
    QStringList hosts;

    bool operator==(const Item& other) const
    {
        return isFolder == other.isFolder && id == other.id && name == other.name && hosts == other.hosts;
    }
};

struct Layout {
    QVector<Item> items;

    bool operator==(const Layout& other) const { return items == other.items; }

    // Every workstation id placed anywhere (top level or in a folder).
    QStringList allHosts() const;
    int indexOfItem(const QString& id, bool folder) const;
    int indexOfFolder(const QString& folderId) const { return indexOfItem(folderId, true); }
    // Folder id holding hostId, or empty when it is at the top level / absent.
    QString folderOf(const QString& hostId) const;
};

constexpr int MaximumFolderNameLength = 64;

// Never fails: empty, corrupt or wrong-version input gives an empty layout,
// and bad entries (wrong types, duplicates, empty ids) are skipped.
Layout parse(const QByteArray& json);
QByteArray toJson(const Layout& layout);

// Saved layout plus the live workstation list: the FULL arrangement. Saved
// workstations that are not live right now (offline, or missing from one broker
// poll) keep their place and folder membership; new live ones go at the end in
// live order; duplicates are removed. Folders with fewer than two members
// (counting offline ones) dissolve (see normalize). Edits are applied to this
// full layout and saved, so nothing is lost because a host was missing.
Layout merge(const Layout& saved, const QStringList& liveHostIds);

// What the user sees: the full layout without workstations that are not live,
// and without folders that have no live member. A folder with a single live
// member still shows as a folder.
Layout visible(const Layout& full, const QStringList& liveHostIds);

// Dissolves folders with one member (it takes the folder's place), removes
// empty folders, duplicate hosts and duplicate/empty folder ids.
void normalize(Layout& layout);

// Trims, limits the length and falls back to "Folder".
QString cleanFolderName(const QString& name);

// Moves a top-level item (host or folder, by id) to sit BEFORE the item that
// is at beforeIndex (index in the list as it is before the move). An index at
// or past the end means "to the end". Returns false when nothing changes.
bool moveTopLevel(Layout& layout, const QString& itemId, bool isFolder, int beforeIndex);
// Same for a member within its folder.
bool moveInFolder(Layout& layout, const QString& folderId, const QString& hostId, int beforeIndex);
// The same moves, where beforeIndex counts only what visible() shows (the
// index the UI knows); offline items in between keep their places.
bool moveTopLevelVisible(Layout& full, const QStringList& liveHostIds, const QString& itemId, bool isFolder,
                         int beforeVisibleIndex);
bool moveInFolderVisible(Layout& full, const QStringList& liveHostIds, const QString& folderId,
                         const QString& hostId, int beforeVisibleIndex);

// Two top-level workstations become a new folder at target's position,
// holding target then dragged. Returns false (layout unchanged) otherwise.
bool createFolder(Layout& layout, const QString& draggedHostId, const QString& targetHostId,
                  const QString& newFolderId, const QString& name = QString());
// Adds a workstation (top level, or from another folder) to the end of a folder.
bool addToFolder(Layout& layout, const QString& hostId, const QString& folderId);
// Takes a member out; it lands right after its folder. A folder left with one
// member dissolves.
bool removeFromFolder(Layout& layout, const QString& hostId);
// Deletes the folder; members go back at its position in their order.
bool removeFolder(Layout& layout, const QString& folderId);
bool renameFolder(Layout& layout, const QString& folderId, const QString& name);

}
