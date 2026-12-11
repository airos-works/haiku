/*
 * Copyright 2005, Axel Dörfler, axeld@pinc-software.de.
 * Distributed under the terms of the MIT License.
 */

/**	This file contains the final part of the ".init" and ".fini" sections in
 *	the ELF executable. It is tightly connected to crti.S.
 *	Have a look at crti.S to find a description of what happens here.
 */

.section .init
	// the image ID and program args are still on the stack
	rts

.section .fini
	// the image ID and program args are still on the stack
	rts

/* The stack of a program linked with this object is not executable. */
.section .note.GNU-stack, "", %progbits
