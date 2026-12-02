/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef OPENGL_LOADER_H
#define OPENGL_LOADER_H


#include <SupportDefs.h>


class TermRenderer;


/*!	Whether Terminal draws with OpenGL, decided once for the process and
	remembered for the machine.

	The OpenGL renderer (the Terminal-OpenGL add-on) is only worth it on a
	GPU: Mesa's software renderers are slower than Terminal's own, and only
	making a context costs 11 MiB that stay in the process. So whether OpenGL
	runs on a GPU is found out by a helper ("Terminal --probe-opengl") that
	makes the renderer once and exits, and is kept in
	~/config/settings/Terminal/OpenGL with the renderer's name. A GPU found
	usable is used from then on, checked again by each process that makes
	its renderer; a software renderer is believed until the next boot (a GPU
	driver may come up then), or until the GL environment variables change.
	The add-on is not loaded where OpenGL is not used, and is unloaded again
	when a renderer is turned down.
*/
class OpenGLLoader {
public:
	/*!	The OpenGL renderer for a view, or NULL where it is not used (no
		OpenGL, a software renderer, the "Renderer" setting or
		TERMINAL_RENDERER, or the check has not answered yet).
		\a _choose tells whether Terminal picks the faster of it and the
		software renderer, or was told to use it.
	*/
	static	TermRenderer*		CreateRenderer(bool& _choose);

	//! Changes when the check found OpenGL usable: views without an OpenGL
	//! renderer then ask again.
	static	int32				Generation();

	//! Whether this process is the helper, and its main().
	static	bool				IsProbe(int argc, char** argv);
	static	int					Probe();
};


#endif	// OPENGL_LOADER_H
