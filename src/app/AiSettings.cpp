#include "AiSettings.h"

#include <QCoreApplication>
#include <QStringList>

#include <utility>

using namespace Qt::StringLiterals;

namespace ws::aisettings {

namespace {

QString translated(const char* source)
{
    return QCoreApplication::translate("AiSettings", source);
}

// ---- the table -----------------------------------------------------------------
//
// Titles are what the settings page says (the user sees them on the card);
// each is written out as QT_TRANSLATE_NOOP so that lupdate finds it.

struct Head {
    const char* key;
    const char* title;
    const char* section;
    int tab;
};

Entry entry(const Head& head)
{
    Entry e;
    e.key = QString::fromLatin1(head.key);
    e.title = head.title;
    e.section = QString::fromLatin1(head.section);
    e.tab = head.tab;
    if (e.section == u"paste_file") // a card of the 插件 page, not a row the search finds
        e.rowTitle = "";
    return e;
}

// The member pointer is the drift guard: a renamed or deleted Settings
// member breaks the build here instead of leaving a stale row. It is
// otherwise unused -- the search reads key/title/section/tab only.
template <typename T>
Entry entry(const Head& head, T Settings::*)
{
    return entry(head);
}

// A size limit in MB for one kind of file (ContentSizeLimits::Kind, kept
// as the same kind of drift guard).
Entry sizeMB(const Head& head, ContentSizeLimits::Kind)
{
    return entry(head);
}

// A setting with no row the search finds: kept so the table stays complete.
Entry hidden(const char* key)
{
    Entry e;
    e.key = QString::fromLatin1(key);
    e.hidden = true;
    return e;
}

std::vector<Entry> buildCatalog()
{
    std::vector<Entry> t;
    const auto add = [&t](Entry e) -> Entry& { return t.emplace_back(std::move(e)); };

    // ---- 快捷键 ----
    add(entry({"Launcher/DoubleCtrl", QT_TRANSLATE_NOOP("AiSettings", "双击 Ctrl、Alt 或 Shift 打开"), "shortcuts", 0}, &Settings::doubleCtrl));
    add(entry({"Launcher/DoubleTapKey", QT_TRANSLATE_NOOP("AiSettings", "双击哪个键"), "shortcuts", 0}, &Settings::doubleTapKey));
    add(entry({"Launcher/DoubleCtrlKey", QT_TRANSLATE_NOOP("AiSettings", "用哪一边"), "shortcuts", 0}, &Settings::doubleCtrlKey));
    add(entry({"Launcher/DoubleCtrlPauseInGames", QT_TRANSLATE_NOOP("AiSettings", "玩游戏时不响应双击 Ctrl、Alt 或 Shift"), "shortcuts", 0}, &Settings::doubleCtrlPauseInGames));
    add(entry({"Launcher/DoubleCtrlPauseInFullScreen", QT_TRANSLATE_NOOP("AiSettings", "任何程序全屏时都不响应双击 Ctrl、Alt 或 Shift"), "shortcuts", 0}, &Settings::doubleCtrlPauseInFullScreen));
    add(entry({"Launcher/DoubleCtrlExcludedApps", QT_TRANSLATE_NOOP("AiSettings", "在这些程序里不响应双击 Ctrl、Alt 或 Shift"), "shortcuts", 0}, &Settings::doubleCtrlExcludedApps));
    add(entry({"Launcher/Hotkey", QT_TRANSLATE_NOOP("AiSettings", "快捷键"), "shortcuts", 0}, &Settings::hotkey));
    add(entry({"Launcher/PanelHotkey", QT_TRANSLATE_NOOP("AiSettings", "直接打开搜索面板"), "shortcuts", 0}, &Settings::panelHotkey));
    add(entry({"Launcher/SettingsHotkey", QT_TRANSLATE_NOOP("AiSettings", "打开设置"), "shortcuts", 0}, &Settings::settingsHotkey));
    add(entry({"Launcher/ShortcutAgain", QT_TRANSLATE_NOOP("AiSettings", "再次按下快捷键时"), "shortcuts", 0}, &Settings::shortcutAgain));

    // ---- 系统整合 › 任务栏: Win+S、开始菜单打字、托盘点击 ----
    add(entry({"Taskbar/WinS", QT_TRANSLATE_NOOP("AiSettings", "用 Win+S 打开 Win顺"), "taskbar", 3}, &Settings::taskbarWinS));
    add(entry({"Taskbar/StartMenuTyping", QT_TRANSLATE_NOOP("AiSettings", "在开始菜单里打字，也用 Win顺 搜索"), "taskbar", 3}, &Settings::taskbarStartTyping));
    add(entry({"Taskbar/TrayLeftAction", QT_TRANSLATE_NOOP("AiSettings", "左键单击托盘图标"), "taskbar", 3}, &Settings::trayLeftAction));
    add(entry({"Taskbar/TrayMiddleAction", QT_TRANSLATE_NOOP("AiSettings", "中键单击托盘图标"), "taskbar", 3}, &Settings::trayMiddleAction));

    // ---- 系统整合: 文件管理器、资源管理器、对话框 ----
    {
        add(entry({"Launcher/FileManager", QT_TRANSLATE_NOOP("AiSettings", "用哪个文件管理器打开文件夹"), "files_and_dialogs", 0}, &Settings::fileManager));
    }
    add(entry({"Launcher/FileManagerOpenCommand", QT_TRANSLATE_NOOP("AiSettings", "其他文件管理器的命令"), "files_and_dialogs", 0}, &Settings::fileManagerOpenCommand));
    add(entry({"Launcher/FileManagerRevealCommand", QT_TRANSLATE_NOOP("AiSettings", "其他文件管理器：显示所在位置的命令"), "files_and_dialogs", 0}, &Settings::fileManagerRevealCommand));
    add(entry({"Launcher/ExplorerMenu", QT_TRANSLATE_NOOP("AiSettings", "资源管理器右键“用 Win顺 搜索此处”"), "files_and_dialogs", 0}, &Settings::explorerMenu));
    add(entry({"Launcher/ExplorerPinPicture", QT_TRANSLATE_NOOP("AiSettings", "资源管理器右键“贴到屏幕（Win顺）”"), "files_and_dialogs", 0}, &Settings::explorerPinPicture));
    add(entry({"Launcher/ExplorerHangPicture", QT_TRANSLATE_NOOP("AiSettings", "资源管理器右键“挂到晾衣绳（Win顺）”"), "files_and_dialogs", 0}, &Settings::explorerHangPicture));
    add(entry({"Launcher/UriProtocol", QT_TRANSLATE_NOOP("AiSettings", "winshun:// 链接"), "files_and_dialogs", 0}, &Settings::uriProtocol));
    add(entry({"Launcher/ExplorerTyping", QT_TRANSLATE_NOOP("AiSettings", "在资源管理器里直接打字搜索"), "files_and_dialogs", 0}, &Settings::explorerTyping));
    add(entry({"Launcher/DesktopTyping", QT_TRANSLATE_NOOP("AiSettings", "在桌面上直接打字搜索"), "files_and_dialogs", 0}, &Settings::desktopTyping));
    add(entry({"Launcher/SpacePreview", QT_TRANSLATE_NOOP("AiSettings", "按空格预览文件"), "files_and_dialogs", 0}, &Settings::spacePreview));
    add(entry({"Launcher/OpusTyping", QT_TRANSLATE_NOOP("AiSettings", "在 Directory Opus 里直接打字搜索"), "files_and_dialogs", 0}, &Settings::opusTyping));
    add(entry({"Launcher/OneCommanderTyping", QT_TRANSLATE_NOOP("AiSettings", "在 OneCommander 里直接打字搜索"), "files_and_dialogs", 0}, &Settings::oneCommanderTyping));
    add(entry({"Launcher/EverythingCompat", QT_TRANSLATE_NOOP("AiSettings", "让其他软件把 Win顺 当作 Everything 搜索"), "files_and_dialogs", 0}, &Settings::everythingCompat));
    {
        Entry& e = add(entry({"Launcher/OpusTypingScope", QT_TRANSLATE_NOOP("AiSettings", "Directory Opus 里打字搜索的范围"), "files_and_dialogs", 0}, &Settings::opusTypingScope));
        e.rowTitle = QT_TRANSLATE_NOOP("AiSettings", "在 Directory Opus 里搜索的范围");
    }
    add(entry({"Launcher/FolderTyping", QT_TRANSLATE_NOOP("AiSettings", "在文件夹里打字时"), "files_and_dialogs", 0}, &Settings::folderTyping));
    add(entry({"Launcher/FolderMenu", QT_TRANSLATE_NOOP("AiSettings", "双击空白处弹出文件夹菜单"), "files_and_dialogs", 1}, &Settings::folderMenu));
    add(entry({"Launcher/FolderMenuExplorer", QT_TRANSLATE_NOOP("AiSettings", "在资源管理器的空白处双击"), "files_and_dialogs", 1}, &Settings::folderMenuExplorer));
    add(entry({"Launcher/FolderMenuDesktop", QT_TRANSLATE_NOOP("AiSettings", "在桌面的空白处双击"), "files_and_dialogs", 1}, &Settings::folderMenuDesktop));
    add(entry({"Launcher/FolderMenuDouble", QT_TRANSLATE_NOOP("AiSettings", "用鼠标左键双击打开文件夹菜单"), "files_and_dialogs", 1}, &Settings::folderMenuDouble));
    add(entry({"Launcher/FolderMenuMiddle", QT_TRANSLATE_NOOP("AiSettings", "同时用中键打开文件夹菜单"), "files_and_dialogs", 1}, &Settings::folderMenuMiddle));
    add(entry({"Launcher/FolderMenuFavorites", QT_TRANSLATE_NOOP("AiSettings", "菜单里列出收藏的文件夹"), "files_and_dialogs", 1}, &Settings::folderMenuFavorites));
    add(entry({"Launcher/FolderMenuRecent", QT_TRANSLATE_NOOP("AiSettings", "菜单里列出最近的文件夹"), "files_and_dialogs", 1}, &Settings::folderMenuRecent));
    add(entry({"Launcher/FolderMenuWindows", QT_TRANSLATE_NOOP("AiSettings", "菜单里列出别的窗口里的文件夹"), "files_and_dialogs", 1}, &Settings::folderMenuWindows));
    add(entry({"Launcher/FolderMenuFavoriteFolders", QT_TRANSLATE_NOOP("AiSettings", "文件夹菜单的收藏夹显示文件夹"), "files_and_dialogs", 1}, &Settings::folderMenuFavoriteFolders));
    add(entry({"Launcher/FolderMenuFavoriteFiles", QT_TRANSLATE_NOOP("AiSettings", "文件夹菜单的收藏夹显示文件"), "files_and_dialogs", 1}, &Settings::folderMenuFavoriteFiles));
    add(entry({"Launcher/FolderMenuFavoriteApps", QT_TRANSLATE_NOOP("AiSettings", "文件夹菜单的收藏夹显示应用"), "files_and_dialogs", 1}, &Settings::folderMenuFavoriteApps));
    add(entry({"Launcher/FolderMenuFavoritePlaces", QT_TRANSLATE_NOOP("AiSettings", "文件夹菜单的收藏夹显示系统设置"), "files_and_dialogs", 1}, &Settings::folderMenuFavoritePlaces));
    add(entry({"Launcher/FolderMenuFavoriteCommands", QT_TRANSLATE_NOOP("AiSettings", "文件夹菜单的收藏夹显示自定义命令"), "files_and_dialogs", 1}, &Settings::folderMenuFavoriteCommands));
    add(entry({"Launcher/FolderMenuAppsExpanded", QT_TRANSLATE_NOOP("AiSettings", "文件夹菜单里展开收藏的应用"), "files_and_dialogs", 1}, &Settings::folderMenuAppsExpanded));
    add(entry({"Launcher/FolderMenuFavoritesInline", QT_TRANSLATE_NOOP("AiSettings", "收藏夹显示方式"), "files_and_dialogs", 1}, &Settings::folderMenuFavoritesInline));
    add(entry({"Launcher/FolderMenuRecentInline", QT_TRANSLATE_NOOP("AiSettings", "最近的文件夹显示方式"), "files_and_dialogs", 1}, &Settings::folderMenuRecentInline));
    add(entry({"Launcher/FolderMenuWindowsInline", QT_TRANSLATE_NOOP("AiSettings", "已打开的文件夹显示方式"), "files_and_dialogs", 1}, &Settings::folderMenuWindowsInline));
    add(entry({"Launcher/FolderMenuItemSearch", QT_TRANSLATE_NOOP("AiSettings", "文件夹菜单里有“在此搜索”"), "files_and_dialogs", 1}, &Settings::folderMenuItemSearch));
    add(entry({"Launcher/FolderMenuItemCopyPath", QT_TRANSLATE_NOOP("AiSettings", "文件夹菜单里有“复制路径”"), "files_and_dialogs", 1}, &Settings::folderMenuItemCopyPath));
    add(entry({"Launcher/FolderMenuItemCmd", QT_TRANSLATE_NOOP("AiSettings", "文件夹菜单里有“在此打开命令提示符”"), "files_and_dialogs", 1}, &Settings::folderMenuItemCmd));
    add(entry({"Launcher/FolderMenuItemPowerShell", QT_TRANSLATE_NOOP("AiSettings", "文件夹菜单里有“在此打开 PowerShell”"), "files_and_dialogs", 1}, &Settings::folderMenuItemPowerShell));
    add(entry({"Launcher/FolderMenuItemFavorite", QT_TRANSLATE_NOOP("AiSettings", "文件夹菜单里有“收藏这个文件夹”"), "files_and_dialogs", 1}, &Settings::folderMenuItemFavorite));
    add(entry({"Launcher/FolderMenuItemSettings", QT_TRANSLATE_NOOP("AiSettings", "文件夹菜单里有“在菜单末尾显示 Win顺 设置”"), "files_and_dialogs", 1}, &Settings::folderMenuItemSettings));
    add(entry({"Launcher/FolderMenuFiles", QT_TRANSLATE_NOOP("AiSettings", "文件夹菜单的子列也列出文件"), "files_and_dialogs", 1}, &Settings::folderMenuFiles));
    add(entry({"Favorites/DropPie", QT_TRANSLATE_NOOP("AiSettings", "拖文件时按 ` 键，弹出收藏圆盘"), "results", 1}, &Settings::dropPie));
    add(entry({"Launcher/FolderMenuHotkey", QT_TRANSLATE_NOOP("AiSettings", "用快捷键弹出文件夹菜单"), "files_and_dialogs", 1}, &Settings::folderMenuHotkey));
    add(entry({"Launcher/DialogJump", QT_TRANSLATE_NOOP("AiSettings", "Ctrl+G 转到文件管理器的文件夹"), "files_and_dialogs", 2}, &Settings::dialogJump));
    add(entry({"Launcher/DialogBar", QT_TRANSLATE_NOOP("AiSettings", "对话框旁的搜索框"), "files_and_dialogs", 2}, &Settings::dialogBar));
    {
        Entry& e = add(entry({"Launcher/DialogBarPlace", QT_TRANSLATE_NOOP("AiSettings", "对话框旁搜索框的位置"), "files_and_dialogs", 2}, &Settings::dialogBarPlace));
        e.rowTitle = QT_TRANSLATE_NOOP("AiSettings", "搜索框的位置");
    }
    {
        Entry& e = add(entry({"Launcher/DialogBarFolderOnly", QT_TRANSLATE_NOOP("AiSettings", "对话框旁的搜索框只搜当前文件夹"), "files_and_dialogs", 2}, &Settings::dialogBarFolderOnly));
        e.rowTitle = QT_TRANSLATE_NOOP("AiSettings", "搜索的范围");
    }
    {
        Entry& e = add(entry({"Launcher/DialogBarFolderFirst", QT_TRANSLATE_NOOP("AiSettings", "对话框旁的搜索框当前文件夹优先"), "files_and_dialogs", 2}, &Settings::dialogBarFolderFirst));
        e.rowTitle = QT_TRANSLATE_NOOP("AiSettings", "搜索的范围");
    }
    {
        Entry& e = add(entry({"Launcher/DialogBarSuggestions", QT_TRANSLATE_NOOP("AiSettings", "点进对话框旁的搜索框就列出常用位置"), "files_and_dialogs", 2}, &Settings::dialogBarSuggestions));
        e.rowTitle = QT_TRANSLATE_NOOP("AiSettings", "点进来就列出常用位置");
    }
    {
        Entry& e = add(entry({"Launcher/DialogBarSuggestOpen", QT_TRANSLATE_NOOP("AiSettings", "对话框常用位置列出已打开的文件夹"), "files_and_dialogs", 2}, &Settings::dialogBarSuggestOpen));
        e.rowTitle = QT_TRANSLATE_NOOP("AiSettings", "常用位置里列出的内容");
    }
    {
        Entry& e = add(entry({"Launcher/DialogBarSuggestClipboard", QT_TRANSLATE_NOOP("AiSettings", "对话框常用位置列出剪贴板路径"), "files_and_dialogs", 2}, &Settings::dialogBarSuggestClipboard));
        e.rowTitle = QT_TRANSLATE_NOOP("AiSettings", "常用位置里列出的内容");
    }
    {
        Entry& e = add(entry({"Launcher/DialogBarSuggestFavorites", QT_TRANSLATE_NOOP("AiSettings", "对话框常用位置列出收藏夹"), "files_and_dialogs", 2}, &Settings::dialogBarSuggestFavorites));
        e.rowTitle = QT_TRANSLATE_NOOP("AiSettings", "常用位置里列出的内容");
    }
    {
        Entry& e = add(entry({"Launcher/DialogBarSuggestRecent", QT_TRANSLATE_NOOP("AiSettings", "对话框常用位置列出最近使用的文件夹"), "files_and_dialogs", 2}, &Settings::dialogBarSuggestRecent));
        e.rowTitle = QT_TRANSLATE_NOOP("AiSettings", "常用位置里列出的内容");
    }
    {
        add(entry({"Launcher/DialogAutoJump", QT_TRANSLATE_NOOP("AiSettings", "对话框自动转到文件管理器的文件夹"), "files_and_dialogs", 2}, &Settings::dialogAutoJump));
    }
    add(entry({"Launcher/DialogAutoJumpWhen", QT_TRANSLATE_NOOP("AiSettings", "什么时候转"), "files_and_dialogs", 2}, &Settings::dialogAutoJumpWhen));
    add(entry({"Launcher/DialogBarExcludedApps", QT_TRANSLATE_NOOP("AiSettings", "在这些程序的对话框里停用"), "files_and_dialogs", 2}, &Settings::dialogBarExcludedApps));

    // ---- 常规: 启动; 结果列表: 使用记录 ----
    {
        Entry e = entry({"Launcher/Autostart", QT_TRANSLATE_NOOP("AiSettings", "开机时自动启动"), "general", -1});
        add(std::move(e));
    }
    add(entry({"Launcher/StartInBackground", QT_TRANSLATE_NOOP("AiSettings", "启动时不显示搜索框"), "general", -1}, &Settings::startInBackground));
    add(entry({"Launcher/History", QT_TRANSLATE_NOOP("AiSettings", "记住搜索和打开过的项目"), "results", 2}, &Settings::recordHistory));
    add(entry({"Launcher/RememberAdmin", QT_TRANSLATE_NOOP("AiSettings", "记住以管理员身份运行"), "results", 2}, &Settings::rememberAdmin));

    // ---- 外观 ----
    add(entry({"Appearance/ScopeButton", QT_TRANSLATE_NOOP("AiSettings", "范围标签"), "appearance", -1}, &Settings::scopeButton));
    add(entry({"Appearance/OpenAnimation", QT_TRANSLATE_NOOP("AiSettings", "弹出动画"), "appearance", -1}, &Settings::openAnimation));
    add(entry({"Appearance/SearchShadow", QT_TRANSLATE_NOOP("AiSettings", "搜索框阴影"), "appearance", -1}, &Settings::searchShadow));
    add(entry({"Appearance/HoverTips", QT_TRANSLATE_NOOP("AiSettings", "悬停提示"), "appearance", -1}, &Settings::hoverTips));
    {
        Entry& e = add(entry({"Appearance/HoverTipsInterface", QT_TRANSLATE_NOOP("AiSettings", "悬停提示：界面与按钮"), "appearance", -1}, &Settings::hoverTipsInterface));
        e.rowTitle = QT_TRANSLATE_NOOP("AiSettings", "显示哪些悬停提示");
    }
    {
        Entry& e = add(entry({"Appearance/HoverTipsActions", QT_TRANSLATE_NOOP("AiSettings", "悬停提示：结果行操作"), "appearance", -1}, &Settings::hoverTipsActions));
        e.rowTitle = QT_TRANSLATE_NOOP("AiSettings", "显示哪些悬停提示");
    }
    {
        Entry& e = add(entry({"Appearance/HoverTipsPaths", QT_TRANSLATE_NOOP("AiSettings", "悬停提示：路径与详情"), "appearance", -1}, &Settings::hoverTipsPaths));
        e.rowTitle = QT_TRANSLATE_NOOP("AiSettings", "显示哪些悬停提示");
    }
    add(entry({"Appearance/RememberWindowSize", QT_TRANSLATE_NOOP("AiSettings", "记住窗口大小"), "appearance", -1}, &Settings::rememberWindowSize));
    add(entry({"Appearance/SettingsEdgeScroll", QT_TRANSLATE_NOOP("AiSettings", "设置页滚轮触边翻页"), "appearance", -1}, &Settings::settingsEdgeScroll));
    add(entry({"Appearance/Theme", QT_TRANSLATE_NOOP("AiSettings", "主题"), "appearance", -1}, &Settings::theme));
    add(entry({"Appearance/Transparency", QT_TRANSLATE_NOOP("AiSettings", "透明效果"), "appearance", -1}, &Settings::transparency));
    add(entry({"Appearance/Corners", QT_TRANSLATE_NOOP("AiSettings", "圆角"), "appearance", -1}, &Settings::corners));
    add(entry({"Appearance/UiSize", QT_TRANSLATE_NOOP("AiSettings", "界面大小"), "appearance", -1}, &Settings::uiSize));
    add(entry({"Appearance/TaskbarIcon", QT_TRANSLATE_NOOP("AiSettings", "任务栏图标"), "appearance", -1}, &Settings::taskbarIcon));
    add(entry({"Appearance/Language", QT_TRANSLATE_NOOP("AiSettings", "语言"), "appearance", -1}, &Settings::language));

    // ---- 搜索范围 ----
    {
        // GitHub #52. Changing it prunes the index or reads whole disks again.
        Entry& e = add(entry({"Index/Scope", QT_TRANSLATE_NOOP("AiSettings", "索引哪些地方"), "scope", 0}, &Settings::indexScope));
    }
    add(entry({"Index/Folders", QT_TRANSLATE_NOOP("AiSettings", "索引的文件夹"), "scope", 0}, &Settings::indexFolders));
    add(entry({"Index/FolderVerifyHours", QT_TRANSLATE_NOOP("AiSettings", "定时核对"), "scope", 0}, &Settings::folderVerifyHours));
    add(entry({"Index/FollowIndexedLinks", QT_TRANSLATE_NOOP("AiSettings", "自动收录指向已索引磁盘的目录链接"), "scope", 0}, &Settings::followIndexedLinks));
    add(entry({"Index/ExcludedPaths", QT_TRANSLATE_NOOP("AiSettings", "不搜索的文件夹"), "scope", 0}, &Settings::excludedPaths));
    add(entry({"Index/ExcludedNames", QT_TRANSLATE_NOOP("AiSettings", "跳过的文件夹名称"), "scope", 1}, &Settings::excludedNames));
    add(entry({"Index/ExcludedTypes", QT_TRANSLATE_NOOP("AiSettings", "跳过的文件类型"), "scope", 1}, &Settings::excludedTypes));
    add(entry({"Index/ExcludedFileNames", QT_TRANSLATE_NOOP("AiSettings", "跳过的文件名"), "scope", 1}, &Settings::excludedFileNames));
    add(entry({"Index/IncludeRemovableDrives", QT_TRANSLATE_NOOP("AiSettings", "包括 U 盘和移动硬盘"), "scope", 2}, &Settings::includeRemovableDrives));
    add(entry({"Index/RescanOnStartup", QT_TRANSLATE_NOOP("AiSettings", "启动时检查文件变化"), "scope", 2}, &Settings::rescanOnStartup));
    {
        Entry& e = add(entry({"Index/Access", QT_TRANSLATE_NOOP("AiSettings", "索引方式"), "scope", 2}, &Settings::indexAccess));
    }

    // ---- 结果列表 ----
    add(entry({"Results/Sort", QT_TRANSLATE_NOOP("AiSettings", "排序"), "results", 0}, &Settings::sort));
    add(entry({"Results/KindOrder", QT_TRANSLATE_NOOP("AiSettings", "文件和文件夹的顺序"), "results", 0}, &Settings::kindOrder));
    add(entry({"Results/PreferredTypes", QT_TRANSLATE_NOOP("AiSettings", "优先显示的文件类型"), "results", 0}, &Settings::preferredTypes));
    add(entry({"Results/StartList", QT_TRANSLATE_NOOP("AiSettings", "不输入时显示"), "results", 1}, &Settings::startList));
    add(entry({"Results/RecentItems", QT_TRANSLATE_NOOP("AiSettings", "最近打开的数量"), "results", 1}, &Settings::recentItems));
    add(entry({"Results/HomeApps", QT_TRANSLATE_NOOP("AiSettings", "搜索框空着时的常用应用"), "results", 1}, &Settings::homeApps));
    add(entry({"Results/FavoritesOnStart", QT_TRANSLATE_NOOP("AiSettings", "不输入时显示收藏"), "results", 1}, &Settings::favoritesOnStart));
    add(entry({"Results/FavoriteTiles", QT_TRANSLATE_NOOP("AiSettings", "收藏显示为图标"), "results", 1}, &Settings::favoriteTiles));
    add(entry({"Results/FavoriteTileLines", QT_TRANSLATE_NOOP("AiSettings", "收藏图标最多显示行数"), "results", 1}, &Settings::favoriteTileLines));
    add(entry({"Results/DoubleClickToOpen", QT_TRANSLATE_NOOP("AiSettings", "双击打开结果"), "results", 1}, &Settings::doubleClickToOpen));
    add(entry({"Results/ClickPreviews", QT_TRANSLATE_NOOP("AiSettings", "单击预览"), "results", 1}, &Settings::clickPreviews));
    add(entry({"Results/DefaultSystemMenu", QT_TRANSLATE_NOOP("AiSettings", "默认使用系统右键菜单"), "results", 1}, &Settings::defaultSystemMenu));
    add(entry({"Results/TabEntersFavoriteFolder", QT_TRANSLATE_NOOP("AiSettings", "Tab 进入收藏文件夹"), "results", 1}, &Settings::tabEntersFavoriteFolder));
    add(entry({"Results/SearchApps", QT_TRANSLATE_NOOP("AiSettings", "搜索应用"), "results", 1}, &Settings::searchApps));
    add(entry({"Results/SearchWindows", QT_TRANSLATE_NOOP("AiSettings", "列出已打开的窗口"), "results", 1}, &Settings::searchWindows));
    add(entry({"Results/SearchSystem", QT_TRANSLATE_NOOP("AiSettings", "搜索系统设置"), "results", 1}, &Settings::searchSystem));
    add(entry({"Results/RegexMode", QT_TRANSLATE_NOOP("AiSettings", "正则模式"), "results", 1}, &Settings::regexMode));
    add(entry({"Results/FuzzyMode", QT_TRANSLATE_NOOP("AiSettings", "模糊匹配（FZF）"), "results", 1}, &Settings::fuzzyMode));
    add(entry({"Results/MatchChineseVariants", QT_TRANSLATE_NOOP("AiSettings", "简繁体互认"), "results", 1}, &Settings::matchChineseVariants));
    add(entry({"Results/MatchContentVariants", QT_TRANSLATE_NOOP("AiSettings", "内容异形互认"), "results", 1}, &Settings::matchContentVariants));
    add(entry({"Results/ShowModified", QT_TRANSLATE_NOOP("AiSettings", "显示修改日期"), "results", 1}, &Settings::showModified));
    add(entry({"Results/ShowModifiedTime", QT_TRANSLATE_NOOP("AiSettings", "较早的日期也显示时间"), "results", 1}, &Settings::showModifiedTime));
    add(entry({"Results/ShowFileSize", QT_TRANSLATE_NOOP("AiSettings", "显示文件大小"), "results", 1}, &Settings::showFileSize));
    add(entry({"Results/TypeCounts", QT_TRANSLATE_NOOP("AiSettings", "类型标签显示数量"), "results", 3}, &Settings::typeCounts));
    add(entry({"Results/TypeKeywordSpace", QT_TRANSLATE_NOOP("AiSettings", "搜索前缀后按空格直接筛选"), "results", 3}, &Settings::typeKeywordSpace));
    add(entry({"Results/Thumbnails", QT_TRANSLATE_NOOP("AiSettings", "显示图片缩略图"), "results", 1}, &Settings::thumbnails));
    add(entry({"Results/RowActions", QT_TRANSLATE_NOOP("AiSettings", "结果行按钮"), "results", 1}, &Settings::rowActions));
    add(entry({"Results/PreviewWith", QT_TRANSLATE_NOOP("AiSettings", "预览文件"), "results", 1}, &Settings::previewWith));
    {
        Entry e = entry({"Results/PreviewHotkey", QT_TRANSLATE_NOOP("AiSettings", "预览快捷键"), "results", 1});
        add(std::move(e));
    }
    {
        Entry e = entry({"Results/OpenHotkey", QT_TRANSLATE_NOOP("AiSettings", "打开结果的备用键"), "results", 2});
        add(std::move(e));
    }
    add(entry({"Results/Terminal", QT_TRANSLATE_NOOP("AiSettings", "在终端中打开"), "results", 2}, &Settings::terminal));
    {
        Entry e = entry({"Results/TerminalCommand", QT_TRANSLATE_NOOP("AiSettings", "自定义终端命令"), "results", 2});
        add(std::move(e));
    }
    add(entry({"Launcher/SearchLogo", QT_TRANSLATE_NOOP("AiSettings", "搜索框显示 Logo"), "results", 2}, &Settings::searchLogo));
    add(entry({"Launcher/ClearOnOpen", QT_TRANSLATE_NOOP("AiSettings", "每次打开时清空搜索"), "results", 2}, &Settings::clearOnOpen));
    add(entry({"Launcher/ReopenWhereLeft", QT_TRANSLATE_NOOP("AiSettings", "回到上次的位置"), "results", 2}, &Settings::reopenWhereLeft));
    add(entry({"Launcher/KeepPinned", QT_TRANSLATE_NOOP("AiSettings", "一直钉住搜索框"), "results", 2}, &Settings::keepPinned));
    add(entry({"Launcher/PinnedOnTop", QT_TRANSLATE_NOOP("AiSettings", "钉住时在最前"), "results", 2}, &Settings::pinnedOnTop));
    add(entry({"Launcher/EnglishOnOpen", QT_TRANSLATE_NOOP("AiSettings", "打开时切换为英文输入"), "results", 2}, &Settings::englishOnOpen));
    add(entry({"Launcher/ClipboardFill", QT_TRANSLATE_NOOP("AiSettings", "打开时填入刚复制的文字"), "results", 2}, &Settings::clipboardFillSeconds));
    add(entry({"Results/NumberKeys", QT_TRANSLATE_NOOP("AiSettings", "用数字键直接打开"), "results", 2}, &Settings::numberKeys));
    add(entry({"Results/NumberHints", QT_TRANSLATE_NOOP("AiSettings", "序号提示"), "results", 2}, &Settings::numberHints));
    add(entry({"Results/LetterJump", QT_TRANSLATE_NOOP("AiSettings", "字母直达"), "results", 2}, &Settings::letterJump));
    add(entry({"Results/LetterJumpKey", QT_TRANSLATE_NOOP("AiSettings", "字母直达用的键"), "results", 2}, &Settings::letterJumpKey));
    add(entry({"Results/LetterJumpLauncherOnOpen", QT_TRANSLATE_NOOP("AiSettings", "启动器打开即直达"), "results", 2}, &Settings::letterJumpLauncherOnOpen));
    add(entry({"Results/LetterJumpClipboardOnOpen", QT_TRANSLATE_NOOP("AiSettings", "剪贴板打开即直达"), "results", 2}, &Settings::letterJumpClipboardOnOpen));
    add(entry({"Results/LetterJumpDialogBarOnOpen", QT_TRANSLATE_NOOP("AiSettings", "对话框搜索栏进入即直达"), "results", 2}, &Settings::letterJumpDialogBarOnOpen));
    add(entry({"Results/LetterJumpOnOpenDelayMs", QT_TRANSLATE_NOOP("AiSettings", "自动直达延迟（毫秒）"), "results", 2}, &Settings::letterJumpOnOpenDelayMs));

    // ---- 搜索范围 › 文件内容 ----
    add(entry({"Content/Enabled", QT_TRANSLATE_NOOP("AiSettings", "文件内容搜索"), "content", 4}, &Settings::contentSearch));
    add(entry({"Content/Documents", QT_TRANSLATE_NOOP("AiSettings", "搜索文档"), "content", 4}, &Settings::contentDocuments));
    add(entry({"Content/Extensions", QT_TRANSLATE_NOOP("AiSettings", "搜索这些类型的文本文件"), "content", 4}, &Settings::contentExtensions));
    add(entry({"Content/IncludeSystemFolders", QT_TRANSLATE_NOOP("AiSettings", "也搜索系统和程序文件夹"), "content", 4}, &Settings::contentInLowPriority));
    add(entry({"Content/Index", QT_TRANSLATE_NOOP("AiSettings", "建立内容索引"), "content", 4}, &Settings::contentIndex));
    {
        Entry& e = add(entry({"Content/IndexPaused", QT_TRANSLATE_NOOP("AiSettings", "暂停建立内容索引"), "content", 4}, &Settings::contentIndexPaused));
        e.rowTitle = QT_TRANSLATE_NOOP("AiSettings", "建立内容索引"); // its 暂停 / 继续 under that row
    }
    add(entry({"Content/IndexWhenIdle", QT_TRANSLATE_NOOP("AiSettings", "只在电脑空闲时建立索引"), "content", 4}, &Settings::contentIndexWhenIdle));
    add(sizeMB({"Content/MaxFileSizeMB", QT_TRANSLATE_NOOP("AiSettings", "文本和日志的大小上限"), "content", 4}, ContentSizeLimits::Text));
    add(sizeMB({"Content/MaxCodeFileSizeMB", QT_TRANSLATE_NOOP("AiSettings", "源代码的大小上限"), "content", 4}, ContentSizeLimits::Code));
    add(sizeMB({"Content/MaxDataFileSizeMB", QT_TRANSLATE_NOOP("AiSettings", "数据和网页的大小上限"), "content", 4}, ContentSizeLimits::Data));
    add(sizeMB({"Content/MaxDocumentFileSizeMB", QT_TRANSLATE_NOOP("AiSettings", "文档的大小上限"), "content", 4}, ContentSizeLimits::Document));

    // ---- 网页搜索 ----
    add(entry({"WebSearch/Suggestions", QT_TRANSLATE_NOOP("AiSettings", "网页搜索建议"), "web", -1}, &Settings::webSuggestions));
    add(entry({"WebSearch/Fallback", QT_TRANSLATE_NOOP("AiSettings", "没有结果时用网页搜索"), "web", -1}, &Settings::webFallback));
    {
        Entry e = entry({"WebSearch/Shortcuts", QT_TRANSLATE_NOOP("AiSettings", "网页搜索关键词"), "web", -1});
        add(std::move(e));
    }

    // ---- 剪贴板 ----
    add(entry({"Clipboard/Enabled", QT_TRANSLATE_NOOP("AiSettings", "记录剪贴板历史"), "clipboard", 0}, &Settings::clipboard));
    add(entry({"Clipboard/Images", QT_TRANSLATE_NOOP("AiSettings", "记录图片"), "clipboard", 0}, &Settings::clipboardImages));
    add(entry({"Clipboard/Screenshots", QT_TRANSLATE_NOOP("AiSettings", "记录截图"), "clipboard", 0}, &Settings::clipboardScreenshots));
    add(entry({"Clipboard/ClickAction", QT_TRANSLATE_NOOP("AiSettings", "单击一条时"), "clipboard", 0}, &Settings::clipboardClickAction));
    add(entry({"Clipboard/PlainByDefault", QT_TRANSLATE_NOOP("AiSettings", "默认粘贴为纯文本"), "clipboard", 0}, &Settings::clipboardPlainByDefault));
    add(entry({"Clipboard/TypeTextPaste", QT_TRANSLATE_NOOP("AiSettings", "用模拟键盘逐字输入粘贴文字"), "clipboard", 0}, &Settings::clipboardTypeTextPaste));
    add(entry({"Clipboard/KeepPlace", QT_TRANSLATE_NOOP("AiSettings", "粘贴后保持位置"), "clipboard", 0}, &Settings::clipboardKeepPlace));
    add(entry({"Clipboard/KeepPinned", QT_TRANSLATE_NOOP("AiSettings", "打开时钉住"), "clipboard", 0}, &Settings::clipboardKeepPinned));
    add(entry({"Clipboard/KeepDuplicates", QT_TRANSLATE_NOOP("AiSettings", "保留重复项"), "clipboard", 0}, &Settings::clipboardDuplicates));
    add(entry({"Clipboard/PreviewRestore", QT_TRANSLATE_NOOP("AiSettings", "剪贴板再次打开时恢复预览"), "clipboard", 0}, &Settings::clipboardPreviewRestore));
    add(entry({"Clipboard/LinkTitles", QT_TRANSLATE_NOOP("AiSettings", "预览链接时读取网页标题"), "clipboard", 0}, &Settings::clipboardLinkTitles));
    add(entry({"Clipboard/MaskSecrets", QT_TRANSLATE_NOOP("AiSettings", "自动遮住密钥和令牌"), "clipboard", 0}, &Settings::clipboardMaskSecrets));
    add(entry({"Appearance/MaxRows", QT_TRANSLATE_NOOP("AiSettings", "搜索框显示行数"), "appearance", -1}, &Settings::maxRows));
    add(entry({"Clipboard/UiSize", QT_TRANSLATE_NOOP("AiSettings", "剪贴板大小"), "clipboard", 0}, &Settings::clipboardUiSize));
    add(entry({"Clipboard/Simple", QT_TRANSLATE_NOOP("AiSettings", "简洁样式"), "clipboard", 0}, &Settings::clipboardSimple));
    add(entry({"Clipboard/PictureSize", QT_TRANSLATE_NOOP("AiSettings", "图片缩略图"), "clipboard", 0}, &Settings::clipboardPictureSize));
    add(entry({"Clipboard/OpenAt", QT_TRANSLATE_NOOP("AiSettings", "剪贴板打开位置"), "clipboard", 0}, &Settings::clipboardOpenAt));
    add(entry({"Clipboard/PauseInFullScreen", QT_TRANSLATE_NOOP("AiSettings", "全屏时不响应剪贴板快捷键"), "clipboard", 0}, &Settings::clipboardPauseInFullScreen));
    add(entry({"Clipboard/FlipAbove", QT_TRANSLATE_NOOP("AiSettings", "开在光标上方时翻转"), "clipboard", 0}, &Settings::clipboardFlipAbove));
    add(entry({"Clipboard/SearchBoxSide", QT_TRANSLATE_NOOP("AiSettings", "搜索框位置"), "clipboard", 0}, &Settings::clipboardSearchBoxSide));
    add(entry({"Clipboard/SearchBox", QT_TRANSLATE_NOOP("AiSettings", "显示搜索框"), "clipboard", 0}, &Settings::clipboardSearchBox));
    add(entry({"Clipboard/WinV", QT_TRANSLATE_NOOP("AiSettings", "用 Win+V 打开，代替 Windows 自带的剪贴板"), "clipboard", 1}, &Settings::clipboardWinV));
    add(entry({"Clipboard/Hotkey", QT_TRANSLATE_NOOP("AiSettings", "另设快捷键"), "clipboard", 1}, &Settings::clipboardHotkey));
    add(entry({"Clipboard/DoubleTap", QT_TRANSLATE_NOOP("AiSettings", "双击按键打开"), "clipboard", 1}, &Settings::clipboardDoubleTap));
    add(entry({"Clipboard/PastePlainHotkey", QT_TRANSLATE_NOOP("AiSettings", "粘贴为纯文本的快捷键"), "clipboard", 1}, &Settings::pastePlainHotkey));
    add(entry({"Clipboard/HoldToStep", QT_TRANSLATE_NOOP("AiSettings", "按住连按快捷键，松开粘贴"), "clipboard", 1}, &Settings::clipboardHoldToStep));
    add(entry({"Clipboard/PasteElevated", QT_TRANSLATE_NOOP("AiSettings", "粘贴到以管理员身份运行的程序"), "clipboard", 1}, &Settings::clipboardPasteElevated));
    add(entry({"Clipboard/NumberKeys", QT_TRANSLATE_NOOP("AiSettings", "面板内数字键粘贴"), "clipboard", 1}, &Settings::clipboardNumberKeys));
    add(entry({"Clipboard/QuickPaste", QT_TRANSLATE_NOOP("AiSettings", "不打开面板直接粘贴"), "clipboard", 1}, &Settings::clipboardQuickPaste));
    add(entry({"Clipboard/MaxItems", QT_TRANSLATE_NOOP("AiSettings", "最多保留"), "clipboard", 2}, &Settings::clipboardMaxItems));
    add(entry({"Clipboard/MaxDays", QT_TRANSLATE_NOOP("AiSettings", "保留时间"), "clipboard", 2}, &Settings::clipboardMaxDays));
    add(entry({"Clipboard/MissingFiles", QT_TRANSLATE_NOOP("AiSettings", "已不存在的文件记录"), "clipboard", 2}, &Settings::clipboardMissingFiles));

    // ---- 截图历史 (the screenshot is the plugin winshun.capture's, its settings its own) ----
    {
        Entry e = entry({"Capture/Keyword", QT_TRANSLATE_NOOP("AiSettings", "截图历史的关键词"), "clipboard", 0});
        add(std::move(e));
    }

    // ---- 粘贴为文件 (the 插件 page's card) ----
    add(entry({"PasteFile/Enabled", QT_TRANSLATE_NOOP("AiSettings", "粘贴为文件"), "paste_file", 0}, &Settings::pasteFileEnabled));
    {
        add(entry({"PasteFile/CtrlV", QT_TRANSLATE_NOOP("AiSettings", "在资源管理器和桌面按 Ctrl+V"), "paste_file", 0}, &Settings::pasteFileCtrlV));
        add(entry({"PasteFile/Menu", QT_TRANSLATE_NOOP("AiSettings", "右键菜单里的“粘贴为文件”"), "paste_file", 0}, &Settings::pasteFileMenu));
    }

    // ---- 常规 ----
    {
        add(entry({"Launcher/Renderer", QT_TRANSLATE_NOOP("AiSettings", "界面绘制方式"), "general", -1}, &Settings::renderer));
    }

    // Rows the settings window has merged: found by the merged row's title.
    for (Entry& e : t) {
        if (e.key == u"Launcher/FolderMenu")
            e.rowTitle = QT_TRANSLATE_NOOP("AiSettings", "在资源管理器或桌面弹出文件夹快捷菜单");
        else if (e.key == u"Launcher/FolderMenuDouble" || e.key == u"Launcher/FolderMenuMiddle")
            e.rowTitle = QT_TRANSLATE_NOOP("AiSettings", "触发方式");
        else if (e.key == u"Launcher/FolderMenuExplorer" || e.key == u"Launcher/FolderMenuDesktop")
            e.rowTitle = QT_TRANSLATE_NOOP("AiSettings", "触发位置");
        else if (e.key.startsWith(u"Launcher/FolderMenuItem"))
            e.rowTitle = QT_TRANSLATE_NOOP("AiSettings", "菜单里的操作");
        else if (e.key == u"Launcher/FolderMenuFavorites" || e.key == u"Launcher/FolderMenuRecent" || e.key == u"Launcher/FolderMenuWindows")
            e.rowTitle = QT_TRANSLATE_NOOP("AiSettings", "菜单里列出的内容");
        else if ((e.key.startsWith(u"Launcher/FolderMenuFavorite") && e.key != u"Launcher/FolderMenuFavoritesInline")
            || e.key == u"Launcher/FolderMenuAppsExpanded")
            e.rowTitle = QT_TRANSLATE_NOOP("AiSettings", "收藏夹里显示的类型");
        else if (e.key == u"Results/ShowModifiedTime")
            e.rowTitle = QT_TRANSLATE_NOOP("AiSettings", "较早的日期也显示具体时间");
        else if (e.key == u"Clipboard/PreviewRestore") // titled as the search box's row of that name
            e.rowTitle = QT_TRANSLATE_NOOP("AiSettings", "再次打开时恢复预览");
        else if (e.key == u"Launcher/FolderMenuFiles") // on the folder menu's page
            e.rowTitle = QT_TRANSLATE_NOOP("AiSettings", "文件夹的子列也列出文件");
        else if (e.key == u"Results/TerminalCommand") // the box under the terminal's choice
            e.rowTitle = QT_TRANSLATE_NOOP("AiSettings", "在终端中打开");
    }

    // ---- no row: paths and shares, plugins, bookkeeping ----
    for (const char* key : {"Backup/Folder", "Index/Folder", "Capture/PrintScreenBefore", "Launcher/DialogAutoJumpAsked", "Index/FolderHintDismissed",
             "Launcher/AdminTapHinted", "Launcher/AdminDialogHinted", "Launcher/TessoaPickerHinted", "Launcher/RustyfilesStateHinted", "Launcher/ServiceUpdateHinted",
             "Launcher/NoGraphicsDriverHinted",
             "Favorites/DropPieKeyTakenTold",
             "Launcher/FolderMenuOpusBefore", "Launcher/FolderMenuOpusMiddleBefore",
             "Launcher/FolderMenuOpusSingleMiddleBefore", "Plugins/DeveloperMode",
             "Proxy/Mode", "Proxy/Address"}) // where every request goes
        add(hidden(key));
    return t;
}

} // namespace

// ---- the table's public face ---------------------------------------------------------

QString Entry::titleText() const
{
    return title ? translated(title) : key;
}

QString Entry::rowTitleText() const
{
    if (rowTitle)
        return *rowTitle ? translated(rowTitle) : QString();
    return title ? translated(title) : QString();
}

QString Section::titleText() const
{
    return translated(title);
}

const std::vector<Section>& sections()
{
    static const std::vector<Section> all {
        {u"general"_s, QT_TRANSLATE_NOOP("AiSettings", "常规"), u"general"_s},
        {u"shortcuts"_s, QT_TRANSLATE_NOOP("AiSettings", "快捷键与双击 Ctrl、Alt 或 Shift"), u"keys"_s},
        {u"appearance"_s, QT_TRANSLATE_NOOP("AiSettings", "外观"), u"appearance"_s},
        {u"scope"_s, QT_TRANSLATE_NOOP("AiSettings", "搜索范围"), u"scope"_s},
        {u"content"_s, QT_TRANSLATE_NOOP("AiSettings", "文件内容搜索"), u"scope"_s},
        {u"results"_s, QT_TRANSLATE_NOOP("AiSettings", "结果列表"), u"results"_s},
        {u"files_and_dialogs"_s, QT_TRANSLATE_NOOP("AiSettings", "文件管理器与对话框"), u"integration"_s},
        {u"taskbar"_s, QT_TRANSLATE_NOOP("AiSettings", "任务栏"), u"integration"_s},
        {u"clipboard"_s, QT_TRANSLATE_NOOP("AiSettings", "剪贴板"), u"clipboard"_s},
        {u"web"_s, QT_TRANSLATE_NOOP("AiSettings", "网页搜索"), u"plugins"_s},
        {u"paste_file"_s, QT_TRANSLATE_NOOP("AiSettings", "粘贴为文件"), u"plugins"_s},
    };
    return all;
}

const Section* sectionOf(const QString& id)
{
    // Ids of sections merged into another since (winshun://settings/advanced
    // links, AI clients that remember them): that one.
    static constexpr std::pair<QStringView, QStringView> merged[] {{u"advanced", u"general"}, {u"startup", u"general"}};
    QStringView wanted = id;
    for (const auto& [was, now] : merged) {
        if (wanted.compare(was, Qt::CaseInsensitive) == 0)
            wanted = now;
    }
    for (const Section& s : sections()) {
        if (s.id.compare(wanted, Qt::CaseInsensitive) == 0)
            return &s;
    }
    return nullptr;
}

const std::vector<Section>& otherPages()
{
    static const std::vector<Section> all {
        {u"plugins"_s, QT_TRANSLATE_NOOP("AiSettings", "插件"), u"plugins"_s},
        {u"health"_s, QT_TRANSLATE_NOOP("AiSettings", "运行状况"), u"health"_s},
    };
    return all;
}

const std::vector<Entry>& catalog()
{
    static const std::vector<Entry> all = buildCatalog();
    return all;
}

PlaceList settingsPlaces(const QString& settings, const QString& icon, bool webInstalled)
{
    // What else people call a page: the headings on it that are no option
    // (备份), so that "备份设置" leads there. By the section's or page's id.
    static constexpr std::pair<QStringView, QStringView> kWords[] {
        {u"general", u"通用 开机启动 自启动 备份 恢复 还原 网络 代理 存储 诊断 日志 startup backup restore proxy diagnostics"},
        {u"shortcuts", u"快捷键 热键 双击 组合键 呼出 hotkey keyboard"},
        {u"appearance", u"主题 皮肤 颜色 质感 尺寸 布局 字体 图标 语言 theme color font language"},
        {u"scope", u"索引 文件夹 排除 磁盘 网络共享 WSL index folders drives"},
        {u"content", u"全文搜索 内容索引 文件内容 content"},
        {u"results", u"搜索结果 排序 预览 使用记录 历史 文件类型 筛选 sort preview history"},
        {u"files_and_dialogs", u"资源管理器 文件夹菜单 对话框 explorer dialogs"},
        {u"taskbar", u"任务栏 托盘 系统搜索 tray"},
        {u"clipboard", u"剪切板 粘贴板 复制 粘贴 clipboard"},
        {u"web", u"搜索引擎 网址 web"},
        {u"paste_file", u"粘贴成文件 paste"},
        {u"plugins", u"扩展 plugins extensions"},
        {u"health", u"性能 内存 资源 占用 health performance memory"},
    };
    // What asks for the settings at all (SearchEngine's pluginSettingsQuery).
    const QStringList forSettings {u"设置"_s, u"配置"_s, u"settings"_s, u"config"_s};
    PlaceList places;
    const auto add = [&](const QString& key, const QString& name, const QString& origin, QStringList words, const QString& command) {
        PlaceInfo place;
        place.name = name;
        place.key = u"winshun/settings/"_s + key;
        place.command = command;
        place.kind = AppKind::Tool;
        place.icon = icon;
        place.origin = origin;
        words += forSettings;
        words.removeAll(QString());
        words.removeDuplicates();
        place.ownKeywords = std::move(words);
        places.push_back(std::move(place));
    };
    const auto area = [&](const Section& s) {
        QStringList words {s.id, QString::fromUtf8(s.title)}; // the Chinese name, whatever the language
        for (const auto& [id, more] : kWords) {
            if (id == s.id)
                words += more.toString().split(u' ');
        }
        add(s.id, u"%1 › %2"_s.arg(settings, s.titleText()), translated(QT_TRANSLATE_NOOP("AiSettings", "设置页")), std::move(words),
            kSettingsPlaceCommand.toString() + s.id);
    };
    for (const Section& s : sections()) {
        if (!webInstalled && s.id == u"web")
            continue; // no web plugin: no page of its rows to open
        area(s);
    }
    for (const Section& s : otherPages())
        area(s);
    for (const Entry& e : catalog()) {
        if (!webInstalled && e.section == u"web")
            continue;
        const Section* of = sectionOf(e.section);
        if (!of || !visible(e) || !e.title || e.rowTitleText().isEmpty())
            continue;
        // Named by itself, its page said beside it: a row's name is cut short where it is long.
        add(u"option/"_s + e.key, e.titleText(), u"%1 › %2"_s.arg(settings, of->titleText()), {QString::fromUtf8(e.title)},
            kSettingsOptionCommand.toString() + e.key);
    }
    return places;
}

const Entry* find(const QString& key)
{
    const QString wanted = key.trimmed();
    for (const Entry& e : catalog()) {
        if (e.key.compare(wanted, Qt::CaseInsensitive) == 0)
            return &e;
    }
    return nullptr;
}

} // namespace ws::aisettings
