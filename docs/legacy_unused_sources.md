# Archived V6 prototypes

The release and test source lists in the project's CMakeLists.txt determine what ships. Eighteen unused prototype translation units and their headers were moved unchanged to `legacy_removed/v6_unbuilt/` in 6.0.28. They are not alternate live implementations.

- `ui/pages/`: the old page base, preview, map, and hardware-control prototypes.
- `ui/widgets/`: the old channel grid, console, electrode map, inspector, navigation, metric card, and tile view.
- `model/`: prototype channel map, console log, and stimulation models.
- `service/`: prototype analyzer/preview pipelines, SPI service, and safety interlock.

Active routing graphics live in `src/ui/channel_map_panel.cpp`. The active stimulation command checks live in `src/ui/spi_control_panel.cpp`; the archived interlock is not a hardware safety guarantee. Earlier acquisition and TCP receiver prototypes remain at the top level of `legacy_removed/`.
