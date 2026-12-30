# Source build definition enforcing VChar64's layered acyclic dependency architecture:
#
# - `vchar64_core` (STATIC): Headless C64 domain model, QUndoCommands, QImage tile atlas,
#   clipboard codec, and file importers/exporters. Links ONLY Qt6::Core and Qt6::Gui
#   (CPU value types such as QUndoStack, QImage, and QColor; zero Qt6::Widgets or QPA windowing).
# - `vchar64_vice` (STATIC): Headless VICE `.vsf` snapshot parser, modular asset ripper,
#   recipe codec, static RAM analyzer, and atomic undoable merge engine. Links ONLY
#   `vchar64_core`, Qt6::Core, and Qt6::Gui (zero Qt6::Widgets or Qt6::Network).
# - `vchar64_net` (STATIC): Headless Contiki TCP live preview (`ServerPreview`, C89 wire
#   protocol) and HTTPS `AutoUpdater`. Links ONLY `vchar64_core` and Qt6::Network.
# - `vchar64` (EXECUTABLE): Desktop Qt6::Widgets MDI user interface, dock panels, and dialogs.

# ---------------------------------------------------------------------------
# Layer 1: Headless Core Domain & Codec Library (`vchar64_core`)
# ---------------------------------------------------------------------------
set(VCHAR64_CORE_SOURCES
    commands.cpp
    commands.h
    core/animation.cpp
    core/animation.h
    core/asmdialect.cpp
    core/asmdialect.h
    core/assetoptimizer.cpp
    core/assetoptimizer.h
    core/binaryio.h
    core/budgetmerger.h
    core/charsetimagecache.cpp
    core/charsetimagecache.h
    core/clipboardcodec.cpp
    core/clipboardcodec.h
    core/crtfilter.cpp
    core/crtfilter.h
    core/documentimagerenderer.cpp
    core/documentimagerenderer.h
    core/entitylayer.cpp
    core/entitylayer.h
    core/fontimporter.cpp
    core/fontimporter.h
    core/fontkerning.cpp
    core/fontkerning.h
    core/gridselection.cpp
    core/gridselection.h
    core/hardwareprofile.cpp
    core/hardwareprofile.h
    core/imageconverter.cpp
    core/imageconverter.h
    core/indexformat.h
    core/keymap.cpp
    core/keymap.h
    core/materialpalette.cpp
    core/materialpalette.h
    core/navigationinput.cpp
    core/navigationinput.h
    core/result.h
    core/terrainset.cpp
    core/terrainset.h
    core/tileatlascache.cpp
    core/tileatlascache.h
    core/tilesetgridlayout.cpp
    core/tilesetgridlayout.h
    core/tilestamp.cpp
    core/tilestamp.h
    core/viewportcamera.cpp
    core/viewportcamera.h
    fileutils.cpp
    fileutils.h
    palette.cpp
    palette.h
    petscii_roms.qrc
    state.cpp
    state.h
    state_clipboard.cpp
    state_io.cpp
    state_transforms.cpp
    stateexport.cpp
    stateexport.h
    stateimport.cpp
    stateimport.h
    ui/activedocumentrelay.cpp
    ui/activedocumentrelay.h
    utils.cpp
    utils.h
)

qt_add_library(vchar64_core STATIC
    ${VCHAR64_CORE_SOURCES}
)

target_include_directories(vchar64_core
    PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
)

target_link_libraries(vchar64_core
    PUBLIC
    Qt6::Core
    Qt6::Gui
    PRIVATE
    vchar64_warnings
)

# ---------------------------------------------------------------------------
# Layer 1b: Headless VICE Snapshot Studio Library (`vchar64_vice`)
# ---------------------------------------------------------------------------
set(VCHAR64_VICE_SOURCES
    vice/vicedormantscanner.cpp
    vice/vicememoryanalyzer.cpp
    vice/vicememoryanalyzer.h
    vice/vicemerge.cpp
    vice/vicemerge.h
    vice/viceripper.cpp
    vice/viceripper.h
    vice/viceripsession.cpp
    vice/viceripsession.h
    vice/vicesnapshot.cpp
    vice/vicesnapshot.h
    vice/vicetilesetscanner.cpp
    vice/vicetilesetscanner.h
    vice/vicetilesetscanner_internal.h
)

qt_add_library(vchar64_vice STATIC
    ${VCHAR64_VICE_SOURCES}
)

target_include_directories(vchar64_vice
    PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
)

target_link_libraries(vchar64_vice
    PUBLIC
    vchar64_core
    Qt6::Core
    Qt6::Gui
    PRIVATE
    vchar64_warnings
)

# ---------------------------------------------------------------------------
# Layer 2: Headless Network Preview & Updater Library (`vchar64_net`)
# ---------------------------------------------------------------------------
set(VCHAR64_NET_SOURCES
    autoupdater.cpp
    autoupdater.h
    preview/c64previewlayout.cpp
    preview/c64previewlayout.h
    serverpreview.cpp
    serverpreview.h
    serverprotocol.h
)

qt_add_library(vchar64_net STATIC
    ${VCHAR64_NET_SOURCES}
)

target_include_directories(vchar64_net
    PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
)

target_link_libraries(vchar64_net
    PUBLIC
    vchar64_core
    Qt6::Network
    PRIVATE
    vchar64_warnings
)

# ---------------------------------------------------------------------------
# Layer 3: Desktop Qt6::Widgets Application (`vchar64`)
# ---------------------------------------------------------------------------
set(VCHAR64_UI_SOURCES
    aboutdialog.cpp aboutdialog.h
    animationeditordialog.cpp animationeditordialog.h
    bigcharwidget.cpp bigcharwidget.h
    canvaspainting.cpp canvaspainting.h
    charsetbanksdialog.cpp charsetbanksdialog.h
    charsetwidget.cpp charsetwidget.h
    colorrectwidget.cpp colorrectwidget.h
    entityeditordialog.cpp entityeditordialog.h
    exportdialog.cpp exportdialog.h
    exportimagedialog.cpp exportimagedialog.h
    externalcommand.cpp externalcommand.h
    externalcommanddialog.cpp externalcommanddialog.h
    fontkerningdialog.cpp fontkerningdialog.h
    hardwareprofiledialog.cpp hardwareprofiledialog.h
    iconfactory.cpp iconfactory.h
    importbinarydialog.cpp importbinarydialog.h
    importfontdialog.cpp importfontdialog.h
    importimagedialog.cpp importimagedialog.h
    importimagepreviewwidget.cpp importimagepreviewwidget.h
    importkoaladialog.cpp importkoaladialog.h
    importvicedialog.cpp importvicedialog.h
    importvicedialog_footer.cpp
    kerningpreviewwidget.cpp kerningpreviewwidget.h
    keymapeditordialog.cpp keymapeditordialog.h
    mainwindow.cpp mainwindow.h
    mainwindow_banks.cpp
    mainwindow_rooms.cpp
    mappropertiesdialog.cpp mappropertiesdialog.h
    mapwidget.cpp mapwidget.h
    materialpalettedialog.cpp materialpalettedialog.h
    optimizedialog.cpp optimizedialog.h
    palettewidget.cpp palettewidget.h
    preferences.cpp preferences.h
    preferencesdialog.cpp preferencesdialog.h
    scrollareazoomcontroller.cpp scrollareazoomcontroller.h
    selectcolordialog.cpp selectcolordialog.h
    serverconnectdialog.cpp serverconnectdialog.h
    shortcutsdialog.cpp shortcutsdialog.h
    swappensdialog.cpp swappensdialog.h
    terraineditordialog.cpp terraineditordialog.h
    tilepropertiesdialog.cpp tilepropertiesdialog.h
    tilesetwidget.cpp tilesetwidget.h
    ui/dialoghelpers.cpp ui/dialoghelpers.h
    updatedialog.cpp updatedialog.h
    vchar64application.cpp vchar64application.h
    vice_ui/viceinspectorpanel.cpp vice_ui/viceinspectorpanel.h
    vice_ui/vicememorymapbar.cpp vice_ui/vicememorymapbar.h
    vice_ui/vicerecipeio.cpp vice_ui/vicerecipeio.h
    vice_ui/vicescancoordinator.cpp vice_ui/vicescancoordinator.h
    vice_ui/vicethumbnails.cpp vice_ui/vicethumbnails.h
    vice_ui/viceuicommon.cpp vice_ui/viceuicommon.h
    vice_ui/viceviewportcanvas.cpp vice_ui/viceviewportcanvas.h
    vice_ui/viceviewporttoolbar.cpp vice_ui/viceviewporttoolbar.h
    viewportcanvas.cpp viewportcanvas.h
    viewportnavigator.cpp viewportnavigator.h
    welcomewidget.cpp welcomewidget.h
    zoomableview.h
)

set(UI_FORMS
    aboutdialog.ui
    exportdialog.ui
    exportimagedialog.ui
    fontkerningdialog.ui
    importfontdialog.ui
    importimagedialog.ui
    importkoaladialog.ui
    mainwindow.ui
    mappropertiesdialog.ui
    optimizedialog.ui
    preferencesdialog.ui
    selectcolordialog.ui
    serverconnectdialog.ui
    tilepropertiesdialog.ui
    updatedialog.ui
)

add_library(vchar64_ui STATIC
    ${VCHAR64_UI_SOURCES}
    ${UI_FORMS}
)

set_target_properties(vchar64_ui PROPERTIES
    AUTOUIC_SEARCH_PATHS "${CMAKE_CURRENT_SOURCE_DIR}"
)

target_include_directories(vchar64_ui
    PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
)

target_link_libraries(vchar64_ui
    PUBLIC
    vchar64_core
    vchar64_vice
    vchar64_net
    Qt6::Core
    Qt6::Gui
    Qt6::Network
    Qt6::Widgets
    PRIVATE
    vchar64_warnings
)

qt_add_executable(${PROJECT_NAME}
    main.cpp
    resources.qrc
)

set_target_properties(${PROJECT_NAME} PROPERTIES
    WIN32_EXECUTABLE TRUE
    MACOSX_BUNDLE TRUE
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/res/Info.plist"
    MACOSX_BUNDLE_BUNDLE_NAME "VChar64"
    MACOSX_BUNDLE_GUI_IDENTIFIER "moe.retro.VChar64"
    MACOSX_BUNDLE_ICON_FILE "vchar64-icon-mac.icns"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    AUTOUIC_SEARCH_PATHS "${CMAKE_CURRENT_SOURCE_DIR}"
)

if(APPLE)
    set(VCHAR64_MACOS_ICON "${CMAKE_CURRENT_SOURCE_DIR}/res/vchar64-icon-mac.icns")
    set_source_files_properties("${VCHAR64_MACOS_ICON}" PROPERTIES
        MACOSX_PACKAGE_LOCATION "Resources"
    )
    target_sources(${PROJECT_NAME} PRIVATE "${VCHAR64_MACOS_ICON}")
elseif(WIN32)
    target_sources(${PROJECT_NAME} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/res/vchar64.rc")
endif()

target_link_libraries(${PROJECT_NAME}
    PRIVATE
    vchar64_ui
    vchar64_warnings
)

# ---------------------------------------------------------------------------
# Layer 2b: Headless CLI Exporter & Inspector (`vchar64-cli`)
# ---------------------------------------------------------------------------
qt_add_executable(vchar64-cli
    cli/main.cpp
)

target_include_directories(vchar64-cli
    PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
)

target_link_libraries(vchar64-cli
    PRIVATE
    vchar64_core
    vchar64_warnings
    Qt6::Core
    Qt6::Gui
)
