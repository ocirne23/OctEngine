export module Settings.Time;

import Core;
import Core.Time;

// The type is Core's (TimeSettings); main binds it with Globals::time.bindSettings.
export namespace Settings
{
    void registerTime(TimeSettings& s);
}
