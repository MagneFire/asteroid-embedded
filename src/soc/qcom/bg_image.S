	.macro	embed, name, file
	.section .rodata.\name, "a"
	.balign	4
	.global	\name\()_size
\name\()_size:
	.word	2f - 1f
	.global	\name
\name:
1:	.incbin	"\file"
2:
	.endm

	embed	bg_image_headers, BG_IMAGE_HEADERS
	embed	bg_image_code, BG_IMAGE_CODE
