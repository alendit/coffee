
/private/tmp/coffee-bounded-text-inspect.elf:     file format elf32-xtensa-le


Disassembly of section .flash.text:

420435e4 <CoffeeShotRecorder::deliver(coffee_shot_event_t*, unsigned long long*)>:
420435e4:	006136        	entry	a1, 48
420435e7:	080c      	movi.n	a8, 0
420435e9:	0189      	s32i.n	a8, a1, 0
420435eb:	027d      	mov.n	a7, a2
420435ed:	00a022        	movi	a2, 0
420435f0:	069316        	beqz	a3, 4204365d <CoffeeShotRecorder::deliver(coffee_shot_event_t*, unsigned long long*)+0x79>
420435f3:	94bc      	beqz.n	a4, 42043630 <CoffeeShotRecorder::deliver(coffee_shot_event_t*, unsigned long long*)+0x4c>
420435f5:	a0a182        	movi	a8, 0x1a0
420435f8:	808780        	add	a8, a7, a8
420435fb:	311487        	beq	a4, a8, 42043630 <CoffeeShotRecorder::deliver(coffee_shot_event_t*, unsigned long long*)+0x4c>
420435fe:	10c7b2        	addi	a11, a7, 16
42043601:	18c3a2        	addi	a10, a3, 24
42043604:	ce0c81        	l32r	a8, 42036e34 <(anonymous namespace)::pump_strength_pressure_step((anonymous namespace)::PumpDimmerIo&, coffee_pressure_acquisition_t*)+0x144> (40001230 <strcmp>)
42043607:	0008e0        	callx8	a8
4204360a:	2aec      	bnez.n	a10, 42043630 <CoffeeShotRecorder::deliver(coffee_shot_event_t*, unsigned long long*)+0x4c>
4204360c:	682782        	l32i	a8, a7, 0x1a0
4204360f:	692792        	l32i	a9, a7, 0x1a4
42043612:	881b      	addi.n	a8, a8, 1
42043614:	18cc      	bnez.n	a8, 42043619 <CoffeeShotRecorder::deliver(coffee_shot_event_t*, unsigned long long*)+0x35>
42043616:	01c992        	addi	a9, a9, 1
42043619:	6a23a2        	l32i	a10, a3, 0x1a8
4204361c:	6b23b2        	l32i	a11, a3, 0x1ac
4204361f:	2389      	s32i.n	a8, a3, 8
42043621:	3399      	s32i.n	a9, a3, 12
42043623:	20aab0        	or	a10, a10, a11
42043626:	4a8c      	beqz.n	a10, 4204362e <CoffeeShotRecorder::deliver(coffee_shot_event_t*, unsigned long long*)+0x4a>
42043628:	6a6382        	s32i	a8, a3, 0x1a8
4204362b:	6b6392        	s32i	a9, a3, 0x1ac
4204362e:	120c      	movi.n	a2, 1
42043630:	0788      	l32i.n	a8, a7, 0
42043632:	888c      	beqz.n	a8, 4204363e <CoffeeShotRecorder::deliver(coffee_shot_event_t*, unsigned long long*)+0x5a>
42043634:	17a8      	l32i.n	a10, a7, 4
42043636:	01cd      	mov.n	a12, a1
42043638:	20b330        	or	a11, a3, a3
4204363b:	0008e0        	callx8	a8
4204363e:	648c      	beqz.n	a4, 42043648 <CoffeeShotRecorder::deliver(coffee_shot_event_t*, unsigned long long*)+0x64>
42043640:	2388      	l32i.n	a8, a3, 8
42043642:	3398      	l32i.n	a9, a3, 12
42043644:	0489      	s32i.n	a8, a4, 0
42043646:	1499      	s32i.n	a9, a4, 4
42043648:	42cc      	bnez.n	a2, 42043650 <CoffeeShotRecorder::deliver(coffee_shot_event_t*, unsigned long long*)+0x6c>
4204364a:	120c      	movi.n	a2, 1
4204364c:	000346        	j	4204365d <CoffeeShotRecorder::deliver(coffee_shot_event_t*, unsigned long long*)+0x79>
4204364f:	238800        	sext	a8, a8, 7
42043652:	3398      	l32i.n	a9, a3, 12
42043654:	686782        	s32i	a8, a7, 0x1a0
42043657:	696792        	s32i	a9, a7, 0x1a4
4204365a:	fffb06        	j	4204364a <CoffeeShotRecorder::deliver(coffee_shot_event_t*, unsigned long long*)+0x66>
4204365d:	f01d      	retw.n
