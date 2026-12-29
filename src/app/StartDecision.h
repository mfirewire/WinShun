#pragma once

// What a cold start shows (App::startRuntime decides with it; a start while
// already running never reaches here, main.cpp sends the running copy a
// command instead). Explicit asks win over staying in the tray:
//
//   --settings            the settings window, --background or not
//   --query <text>        the launcher with that text, --background or not;
//                         given empty still counts (as it does while running)
//   --toggle              the launcher, unless --background came with it
//                         (nothing to hide yet; the elevated restart from the
//                         launcher asks this way, so its box comes back)
//   plain / --background  the tray when --background was given or the
//                         启动时不显示搜索框 setting is on, else the launcher

namespace ws::startdecision {

enum class Show { Nothing, Launcher, Settings };

inline Show decide(bool background, bool startInBackground, bool toggle, bool hasQuery, bool settings)
{
    if (settings)
        return Show::Settings;
    if (hasQuery)
        return Show::Launcher;
    if (toggle && !background)
        return Show::Launcher;
    if (background || startInBackground)
        return Show::Nothing;
    return Show::Launcher;
}

} // namespace ws::startdecision
