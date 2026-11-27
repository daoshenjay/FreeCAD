# SPDX-License-Identifier: LGPL-2.1-or-later

# /***************************************************************************
# *   Copyright (c) 2019 Victor Titov (DeepSOIC) <vv.titov@gmail.com>       *
# *                                                                         *
# *   This file is part of the FreeCAD CAx development system.              *
# *                                                                         *
# *   This library is free software; you can redistribute it and/or         *
# *   modify it under the terms of the GNU Library General Public           *
# *   License as published by the Free Software Foundation; either          *
# *   version 2 of the License, or (at your option) any later version.      *
# *                                                                         *
# *   This library  is distributed in the hope that it will be useful,      *
# *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
# *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
# *   GNU Library General Public License for more details.                  *
# *                                                                         *
# *   You should have received a copy of the GNU Library General Public     *
# *   License along with this library; see the file COPYING.LIB. If not,    *
# *   write to the Free Software Foundation, Inc., 59 Temple Place,         *
# *   Suite 330, Boston, MA  02111-1307, USA                                *
# *                                                                         *
# ***************************************************************************/

from Show.SceneDetail import SceneDetail

import FreeCAD
import FreeCADGui

# Fields that carry plain numbers inside the Inventor camera text, and the value
# used when one of them is not finite.  The defaults mirror a fresh 3D view.
_NUMBER_FIELDS = {
    "nearDistance": "1",
    "farDistance": "10",
    "focalDistance": "5",
    "height": "6",
    "aspectRatio": "1",
    "position": "0 0 1",
}


def _is_finite(text):
    """True when no number in the Inventor camera text is inf or nan."""
    low = text.lower()
    return "inf" not in low and "nan" not in low


def _sanitise(text):
    """Replace non-finite numbers so the text can be parsed back."""
    lines = []
    for line in text.splitlines():
        parts = line.split()
        if parts and parts[0] in _NUMBER_FIELDS:
            if any("inf" in p.lower() or "nan" in p.lower() for p in parts[1:]):
                line = "  {} {}".format(parts[0], _NUMBER_FIELDS[parts[0]])
        lines.append(line)
    return "\n".join(lines)


class Camera(SceneDetail):
    """Camera(doc): TempoVis plugin for saving and restoring camera."""

    class_id = "SDCamera"

    def __init__(self, doc):
        self.doc = doc
        self.key = "the_cam"

    def _viewer(self):
        gdoc = FreeCADGui.getDocument(self.doc.Name)
        v = gdoc.activeView()
        if not hasattr(v, "getCamera"):
            v = gdoc.mdiViewsOfType("Gui::View3DInventor")[0]
        return v

    def scene_value(self):
        viewer = self._viewer()
        data = viewer.getCamera()
        if _is_finite(data):
            return data

        # Coin's automatic near/far update leaves the clipping planes at
        # infinity when the scene has no usable bounds (an empty document, a
        # view that has not been laid out yet, ...).  Inventor text with "inf"
        # or "nan" is rejected on the way back in, so repair the camera before
        # it is stored: refitting recomputes both planes from the scene.
        try:
            viewer.fitAll()
        except Exception:
            pass
        data = viewer.getCamera()
        if _is_finite(data):
            return data
        return _sanitise(data)

    def apply_data(self, val):
        # The saved string is Inventor text, and the parser rejects it outright
        # when a field holds a non-finite value (e.g. a camera fitted before the
        # view had a valid size).  Restoring the camera is cosmetic, so keep the
        # current view and say what happened instead of aborting the restore.
        try:
            self._viewer().setCamera(val)
        except Exception as err:
            FreeCAD.Console.PrintWarning(
                "Camera: cannot restore the saved camera ({}); keeping the current view.\n".format(err)
            )
