Contributing
============

Please report problems and ideas in the issues of this repository, not to OpenMW or TES3MP. Their developers have nothing to do with this renderer. For a problem please write

* which system, graphics card and driver you use,
* what you did, what happened and what you expected,
* the log and, in Windows, the crash dump if there is one. The [README](README.md) says where they are.

Pull requests are welcome too. [BUILDING.md](BUILDING.md) explains how to build the client, [ARCHITECTURE.md](ARCHITECTURE.md) how the code is organized. Some things to keep in mind:

* The client has to work together with the original TES3MP 0.8.1 on the same server. Don't change the network packets or how the game calculates something that other players see.
* With the standard settings the game should look and play like the original. Everything else is an option.
* Test changes of the renderer with the Vulkan validation layers (`TES3MP_VALIDATE=1`).
* The changes of the TES3MP team in the code of OpenMW are marked with comments, please keep them.
