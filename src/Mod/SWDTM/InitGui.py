# SPDX-License-Identifier: LGPL-2.1-or-later

# SWDTM gui init module
# (c) 2001 Juergen Riegel LGPL
#
# ---------------------------------------------------------------------------
# SWDTM is a *standalone* workbench module.
#
# It registers itself through Gui.addWorkbench(), so it appears in the
# workbench selector and contributes the menus / toolbars that
# Gui/Workbench.cpp builds for it:
#
#   setupMenuBar()   -> "&Windows" > SWDTM  with
#                       SWDTM_Test / SWDTM_CreateDTM / SWDTM_TextLayerDTM /
#                       SWDTM_Volume / SWDTM_Merge / SWDTM_SlopeLines
#   setupToolBars()  -> "SWDTM Tools" toolbar (same commands)
#
# GetClassName() hands the layout work to the C++ class SWDTMGui::Workbench,
# which is registered by AppSWDTMGui.cpp (SWDTMGui::Workbench::init()).
#
# SWDTMGui is imported lazily inside Initialize() so that the commands and the
# SWDTM::FeatureDTM -> SWDTMGui::ViewProviderDTM binding are registered when
# the workbench is first activated.
#
# If SWDTM ever needs to go back to being a pure library module (no workbench,
# no menus -- for consumption by other workbenches), the previous version of
# this file is kept alongside as InitGui.py.bak-libmodule.
# ---------------------------------------------------------------------------


#class SWDTMWorkbench(Workbench):
#    "SWDTM workbench object"

#    MenuText = "SWDTM"
#    ToolTip = "SWDTM workbench"

#    def Initialize(self):
        # load the module
#        import SWDTMGui

#    def GetClassName(self):
#        return "SWDTMGui::Workbench"


#Gui.addWorkbench(SWDTMWorkbench())
import SWDTMGui
