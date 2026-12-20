/* See LICENSE for license details.
 *
 * x86_64.S — hand-written assembly for kwm's two hottest helpers.
 *
 * Both are leaf functions following the System V AMD64 ABI: no stack
 * frame, no register saves, red zone untouched.  They exist because they
 * run on *every* X event (window lookup) and every rule match (string
 * compare); the C fallbacks in kwm.h are used on all other platforms or
 * when built with KWM_NO_ASM=1.
 *
 *   int kwm_streq(const char *a, const char *b);
 *       rdi = a, rsi = b  ->  eax = 1 if equal, 0 otherwise
 *
 *   int kwm_win_find(const unsigned long *wins, int n, unsigned long w);
 *       rdi = wins, esi = n, rdx = w  ->  eax = index or -1
 */
	.text

/* ------------------------------------------------------------------ */
/* int kwm_streq(const char *a, const char *b)                         */
/* ------------------------------------------------------------------ */
	.globl kwm_streq
	.type kwm_streq, @function
kwm_streq:
	xorl %eax, %eax
.Lstreq_loop:
	movzbl (%rdi), %ecx		/* a[i] (zero-extended) */
	movzbl (%rsi), %edx		/* b[i] */
	cmpl %edx, %ecx
	jne  .Lstreq_no		/* different bytes -> not equal */
	testl %ecx, %ecx
	jz   .Lstreq_yes		/* both NUL -> equal */
	incq %rdi
	incq %rsi
	jmp  .Lstreq_loop
.Lstreq_no:
	ret				/* eax = 0 */
.Lstreq_yes:
	movl $1, %eax
	ret
	.size kwm_streq, .-kwm_streq

/* ------------------------------------------------------------------ */
/* int kwm_win_find(const unsigned long *wins, int n, unsigned long w) */
/* ------------------------------------------------------------------ */
	.globl kwm_win_find
	.type kwm_win_find, @function
kwm_win_find:
	testl %esi, %esi
	jle  .Lwinf_notfound
	xorl %eax, %eax
.Lwinf_loop:
	cmpq %rdx, (%rdi,%rax,8)	/* wins[i] == w ? */
	je   .Lwinf_found
	incq %rax
	cmpl %esi, %eax
	jl   .Lwinf_loop
.Lwinf_notfound:
	movl $-1, %eax
	ret
.Lwinf_found:
	ret				/* eax = i */
	.size kwm_win_find, .-kwm_win_find

	.section .note.GNU-stack,"",@progbits