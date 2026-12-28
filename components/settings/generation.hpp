#ifndef OPENMW_COMPONENTS_SETTINGS_GENERATION_H
#define OPENMW_COMPONENTS_SETTINGS_GENERATION_H

namespace Settings
{
    // Goes up whenever a setting may have changed. While it stays the same, values read earlier are still valid.
    unsigned long long generation();
}

#endif
