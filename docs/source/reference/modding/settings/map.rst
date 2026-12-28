Map Settings
############

global
------

:Type:		boolean
:Range:		True/False
:Default:	False

If this value is true, the map window will display the world map, otherwise the local map. 
The setting updates automatically when pressing the local/world map switch button on the map window.

local map hud fog of war
------------------------

:Type:		boolean
:Range:		True/False
:Default:	False

This setting enables fog of war rendering on the HUD map.
Default is Off since with default settings the map is so small that the fog would not obscure anything,
just darken the edges slightly.

local map resolution
--------------------

:Type:		integer
:Range:		>= 1
:Default:	256

This setting controls the resolution of the GUI mode local map window.
Larger values generally increase the visible detail in map.
If this setting is half the local map widget size or smaller, the map will generally be be fairly blurry.
Setting both options to the same value results in a map with good detail.
Values that exceed the local map widget size setting by more than a factor of two
are unlikely to provide much of an improvement in detail since they're subsequently scaled back
to the approximately the map widget size before display.
The video resolution settings interacts with this setting in that regard.

.. warning::
	Increasing this setting can increase cell load times,
	because the map is rendered on demand each time you enter a new cell.
	Large values may exceed video card limits or exhaust VRAM.

This setting can not be configured except by editing the settings configuration file.

local map widget size
---------------------

:Type:		integer
:Range:		>= 1
:Default:	512

This setting controls the canvas size of the GUI mode local map window.
Larger values result in a larger physical map size on screen,
and typically require more panning to see all available portions of the map.
This larger size also enables an overall greater level of detail if the local map resolution setting is also increased.

This setting can not be configured except by editing the settings configuration file.
