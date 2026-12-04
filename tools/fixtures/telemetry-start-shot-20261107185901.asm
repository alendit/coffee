
/private/tmp/coffee-bounded-text-inspect.elf:     file format elf32-xtensa-le


Disassembly of section .flash.text:

42044750 <CoffeeShotRecorder::start_shot(unsigned long long)>:
42044750:	08a136        	entry	a1, 0x450
42044753:	01d272        	addmi	a7, a2, 0x100
42044756:	d80782        	l8ui	a8, a7, 216
42044759:	004816        	beqz	a8, 42044761 <CoffeeShotRecorder::start_shot(unsigned long long)+0x11>
4204475c:	020c      	movi.n	a2, 0
4204475e:	00a7c6        	j	42044a01 <CoffeeShotRecorder::start_shot(unsigned long long)+0x2b1>
42044761:	2288      	l32i.n	a8, a2, 8
42044763:	20a492        	movi	a9, 0x420
42044766:	991a      	add.n	a9, a9, a1
42044768:	0989      	s32i.n	a8, a9, 0
4204476a:	fee816        	beqz	a8, 4204475c <CoffeeShotRecorder::start_shot(unsigned long long)+0xc>
4204476d:	feb596        	bltz	a5, 4204475c <CoffeeShotRecorder::start_shot(unsigned long long)+0xc>
42044770:	02d162        	addmi	a6, a1, 0x200
42044773:	b8a032        	movi	a3, 184
42044776:	363a      	add.n	a3, a6, a3
42044778:	68a1c2        	movi	a12, 0x168
4204477b:	0b0c      	movi.n	a11, 0
4204477d:	03ad      	mov.n	a10, a3
4204477f:	c46281        	l32r	a8, 42035908 <coffee_data_plane_display_rotation_request+0x1e4> (400011e8 <memset>)
42044782:	0008e0        	callx8	a8
42044785:	20a482        	movi	a8, 0x420
42044788:	881a      	add.n	a8, a8, a1
4204478a:	0888      	l32i.n	a8, a8, 0
4204478c:	32a8      	l32i.n	a10, a2, 12
4204478e:	03ed      	mov.n	a14, a3
42044790:	04cd      	mov.n	a12, a4
42044792:	20d550        	or	a13, a5, a5
42044795:	0008e0        	callx8	a8
42044798:	24a482        	movi	a8, 0x424
4204479b:	881a      	add.n	a8, a8, a1
4204479d:	08a9      	s32i.n	a10, a8, 0
4204479f:	fb9a16        	beqz	a10, 4204475c <CoffeeShotRecorder::start_shot(unsigned long long)+0xc>
420447a2:	b80682        	l8ui	a8, a6, 184
420447a5:	fb3816        	beqz	a8, 4204475c <CoffeeShotRecorder::start_shot(unsigned long long)+0xc>
420447a8:	d90682        	l8ui	a8, a6, 217
420447ab:	fad816        	beqz	a8, 4204475c <CoffeeShotRecorder::start_shot(unsigned long long)+0xc>
420447ae:	bf2182        	l32i	a8, a1, 0x2fc
420447b1:	fa7816        	beqz	a8, 4204475c <CoffeeShotRecorder::start_shot(unsigned long long)+0xc>
420447b4:	20a492        	movi	a9, 0x420
420447b7:	10c282        	addi	a8, a2, 16
420447ba:	991a      	add.n	a9, a9, a1
420447bc:	0989      	s32i.n	a8, a9, 0
420447be:	08ad      	mov.n	a10, a8
420447c0:	68a1c2        	movi	a12, 0x168
420447c3:	03bd      	mov.n	a11, a3
420447c5:	826642        	s32i	a4, a6, 0x208
420447c8:	836652        	s32i	a5, a6, 0x20c
420447cb:	c85381        	l32r	a8, 42036918 <coffee_data_plane_set_identity+0xf0> (400011f4 <memcpy>)
420447ce:	0008e0        	callx8	a8
420447d1:	78a1a2        	movi	a10, 0x178
420447d4:	0b0c      	movi.n	a11, 0
420447d6:	0c2c      	movi.n	a12, 32
420447d8:	a2aa      	add.n	a10, a2, a10
420447da:	c44b81        	l32r	a8, 42035908 <coffee_data_plane_display_rotation_request+0x1e4> (400011e8 <memset>)
420447dd:	0008e0        	callx8	a8
420447e0:	24a492        	movi	a9, 0x424
420447e3:	3102b2        	l8ui	a11, a2, 49
420447e6:	991a      	add.n	a9, a9, a1
420447e8:	0998      	l32i.n	a9, a9, 0
420447ea:	0a0c      	movi.n	a10, 0
420447ec:	080c      	movi.n	a8, 0
420447ee:	2bbc      	beqz.n	a11, 42044824 <CoffeeShotRecorder::start_shot(unsigned long long)+0xd4>
420447f0:	ffd6a1        	l32r	a10, 42044748 <_ZN18CoffeeShotRecorder20emit_current_qualityEym$part$0+0x5c> (84222325 <_rtc_reserved_end+0x24122325>)
420447f3:	ffd681        	l32r	a8, 4204474c <_ZN18CoffeeShotRecorder20emit_current_qualityEym$part$0+0x60> (cbf29ce4 <_rtc_reserved_end+0x6be29ce4>)
420447f6:	31c2b2        	addi	a11, a2, 49
420447f9:	b3a1c2        	movi	a12, 0x1b3
420447fc:	000546        	j	42044815 <CoffeeShotRecorder::start_shot(unsigned long long)+0xc5>
420447ff:	00          	.byte	00
42044800:	30ada0        	xor	a10, a13, a10
42044803:	828c80        	mull	a8, a12, a8
42044806:	11da80        	slli	a13, a10, 8
42044809:	d8da      	add.n	a13, a8, a13
4204480b:	a28ca0        	muluh	a8, a12, a10
4204480e:	82aca0        	mull	a10, a12, a10
42044811:	8d8a      	add.n	a8, a13, a8
42044813:	bb1b      	addi.n	a11, a11, 1
42044815:	000bd2        	l8ui	a13, a11, 0
42044818:	fe4d56        	bnez	a13, 42044800 <CoffeeShotRecorder::start_shot(unsigned long long)+0xb0>
4204481b:	20b8a0        	or	a11, a8, a10
4204481e:	2bcc      	bnez.n	a11, 42044824 <CoffeeShotRecorder::start_shot(unsigned long long)+0xd4>
42044820:	1a0c      	movi.n	a10, 1
42044822:	080c      	movi.n	a8, 0
42044824:	28a4b2        	movi	a11, 0x428
42044827:	bb1a      	add.n	a11, a11, a1
42044829:	6662a2        	s32i	a10, a2, 0x198
4204482c:	676282        	s32i	a8, a2, 0x19c
4204482f:	0b99      	s32i.n	a9, a11, 0
42044831:	080c      	movi.n	a8, 0
42044833:	0b0c      	movi.n	a11, 0
42044835:	0a0c      	movi.n	a10, 0
42044837:	0c0c      	movi.n	a12, 0
42044839:	6862b2        	s32i	a11, a2, 0x1a0
4204483c:	6962a2        	s32i	a10, a2, 0x1a4
4204483f:	e95282        	s16i	a8, a2, 0x1d2
42044842:	7762c2        	s32i	a12, a2, 0x1dc
42044845:	d94782        	s8i	a8, a7, 217
42044848:	6c62b2        	s32i	a11, a2, 0x1b0
4204484b:	6d62a2        	s32i	a10, a2, 0x1b4
4204484e:	6e6242        	s32i	a4, a2, 0x1b8
42044851:	6f6252        	s32i	a5, a2, 0x1bc
42044854:	03d2a2        	addmi	a10, a2, 0x300
42044857:	e04a82        	s8i	a8, a10, 224
4204485a:	43d262        	addmi	a6, a2, 0x4300
4204485d:	0406a2        	l8ui	a10, a6, 4
42044860:	5d0c      	movi.n	a13, 5
42044862:	0d46a2        	s8i	a10, a6, 13
42044865:	43ddd2        	addmi	a13, a13, 0x4300
42044868:	24a482        	movi	a8, 0x424
4204486b:	ea0c      	movi.n	a10, 14
4204486d:	d2da      	add.n	a13, a2, a13
4204486f:	881a      	add.n	a8, a8, a1
42044871:	43daa2        	addmi	a10, a10, 0x4300
42044874:	08d9      	s32i.n	a13, a8, 0
42044876:	20bdd0        	or	a11, a13, a13
42044879:	6c0c      	movi.n	a12, 6
4204487b:	80a2a0        	add	a10, a2, a10
4204487e:	c82681        	l32r	a8, 42036918 <coffee_data_plane_set_identity+0xf0> (400011f4 <memcpy>)
42044881:	0008e0        	callx8	a8
42044884:	0b06f2        	l8ui	a15, a6, 11
42044887:	2ca492        	movi	a9, 0x42c
4204488a:	44d282        	addmi	a8, a2, 0x4400
4204488d:	1446f2        	s8i	a15, a6, 20
42044890:	991a      	add.n	a9, a9, a1
42044892:	0008a2        	l8ui	a10, a8, 0
42044895:	0989      	s32i.n	a8, a9, 0
42044897:	24a482        	movi	a8, 0x424
4204489a:	881a      	add.n	a8, a8, a1
4204489c:	08d8      	l32i.n	a13, a8, 0
4204489e:	46d232        	addmi	a3, a2, 0x4600
420448a1:	faac      	beqz.n	a10, 420448d4 <CoffeeShotRecorder::start_shot(unsigned long long)+0x184>
420448a3:	35a4b2        	movi	a11, 0x435
420448a6:	aaba      	add.n	a10, a10, a11
420448a8:	11aac0        	slli	a10, a10, 4
420448ab:	a2aa      	add.n	a10, a2, a10
420448ad:	0ab8      	l32i.n	a11, a10, 0
420448af:	1aa8      	l32i.n	a10, a10, 4
420448b1:	1f35a7        	bltu	a5, a10, 420448d4 <CoffeeShotRecorder::start_shot(unsigned long long)+0x184>
420448b4:	28a482        	movi	a8, 0x428
420448b7:	881a      	add.n	a8, a8, a1
420448b9:	0898      	l32i.n	a9, a8, 0
420448bb:	029a57        	bne	a10, a5, 420448c1 <CoffeeShotRecorder::start_shot(unsigned long long)+0x171>
420448be:	1234b7        	bltu	a4, a11, 420448d4 <CoffeeShotRecorder::start_shot(unsigned long long)+0x184>
420448c1:	c0a5a0        	sub	a10, a5, a10
420448c4:	01b4b7        	bgeu	a4, a11, 420448c9 <CoffeeShotRecorder::start_shot(unsigned long long)+0x179>
420448c7:	aa0b      	addi.n	a10, a10, -1
420448c9:	c0b4b0        	sub	a11, a4, a11
420448cc:	4acc      	bnez.n	a10, 420448d4 <CoffeeShotRecorder::start_shot(unsigned long long)+0x184>
420448ce:	f2d1a1        	l32r	a10, 42041414 <fail_attempt+0x8c> (7a120 <_rtc_slow_length+0x798f8>)
420448d1:	57bab7        	bgeu	a10, a11, 4204492c <CoffeeShotRecorder::start_shot(unsigned long long)+0x1dc>
420448d4:	172392        	l32i	a9, a3, 92
420448d7:	1623a2        	l32i	a10, a3, 88
420448da:	ffc9b2        	addi	a11, a9, -1
420448dd:	93b9a0        	movnez	a11, a9, a10
420448e0:	ffcac2        	addi	a12, a10, -1
420448e3:	053b57        	bltu	a11, a5, 420448ec <CoffeeShotRecorder::start_shot(unsigned long long)+0x19c>
420448e6:	4095b7        	bne	a5, a11, 4204492a <CoffeeShotRecorder::start_shot(unsigned long long)+0x1da>
420448e9:	3dbc47        	bgeu	a12, a4, 4204492a <CoffeeShotRecorder::start_shot(unsigned long long)+0x1da>
420448ec:	c09590        	sub	a9, a5, a9
420448ef:	01b4a7        	bgeu	a4, a10, 420448f4 <CoffeeShotRecorder::start_shot(unsigned long long)+0x1a4>
420448f2:	990b      	addi.n	a9, a9, -1
420448f4:	c0a4a0        	sub	a10, a4, a10
420448f7:	f9ec      	bnez.n	a9, 4204492a <CoffeeShotRecorder::start_shot(unsigned long long)+0x1da>
420448f9:	f2c691        	l32r	a9, 42041414 <fail_attempt+0x8c> (7a120 <_rtc_slow_length+0x798f8>)
420448fc:	2a39a7        	bltu	a9, a10, 4204492a <CoffeeShotRecorder::start_shot(unsigned long long)+0x1da>
420448ff:	24a482        	movi	a8, 0x424
42044902:	61a0b2        	movi	a11, 97
42044905:	881a      	add.n	a8, a8, a1
42044907:	0406c2        	l8ui	a12, a6, 4
4204490a:	6003a2        	l8ui	a10, a3, 96
4204490d:	46dbb2        	addmi	a11, a11, 0x4600
42044910:	0068f2        	s32i	a15, a8, 0
42044913:	80b2b0        	add	a11, a2, a11
42044916:	201110        	or	a1, a1, a1
42044919:	fe14a5        	call8	42042a64 <(anonymous namespace)::same_scale_device(unsigned char, unsigned char const*, unsigned char, unsigned char const*)>
4204491c:	24a482        	movi	a8, 0x424
4204491f:	881a      	add.n	a8, a8, a1
42044921:	08f8      	l32i.n	a15, a8, 0
42044923:	0a9d      	mov.n	a9, a10
42044925:	0000c6        	j	4204492c <CoffeeShotRecorder::start_shot(unsigned long long)+0x1dc>
42044928:	00          	.byte	00
42044929:	090c00        	l32e	a0, a12, -64
4204492c:	0c06b2        	l8ui	a11, a6, 12
4204492f:	0a0c      	movi.n	a10, 0
42044931:	1c0c      	movi.n	a12, 1
42044933:	83cab0        	moveqz	a12, a10, a11
42044936:	1b0c      	movi.n	a11, 1
42044938:	83baf0        	moveqz	a11, a10, a15
4204493b:	10bcb0        	and	a11, a12, a11
4204493e:	1099b0        	and	a9, a9, a11
42044941:	24a482        	movi	a8, 0x424
42044944:	0c0c      	movi.n	a12, 0
42044946:	0b0c      	movi.n	a11, 0
42044948:	154692        	s8i	a9, a6, 21
4204494b:	881a      	add.n	a8, a8, a1
4204494d:	090c      	movi.n	a9, 0
4204494f:	0b56a2        	s16i	a10, a6, 22
42044952:	86a9      	s32i.n	a10, a6, 32
42044954:	96a9      	s32i.n	a10, a6, 36
42044956:	66c9      	s32i.n	a12, a6, 24
42044958:	02ad      	mov.n	a10, a2
4204495a:	76b9      	s32i.n	a11, a6, 28
4204495c:	284692        	s8i	a9, a6, 40
4204495f:	0899      	s32i.n	a9, a8, 0
42044961:	c6c9      	s32i.n	a12, a6, 48
42044963:	0d66b2        	s32i	a11, a6, 52
42044966:	201110        	or	a1, a1, a1
42044969:	fe60e5        	call8	42042f78 <CoffeeShotRecorder::reset_scale_policy()>
4204496c:	46d2a2        	addmi	a10, a2, 0x4600
4204496f:	0a0aa2        	l8ui	a10, a10, 10
42044972:	ba8c      	beqz.n	a10, 42044981 <CoffeeShotRecorder::start_shot(unsigned long long)+0x231>
42044974:	24a492        	movi	a9, 0x424
42044977:	991a      	add.n	a9, a9, a1
42044979:	0998      	l32i.n	a9, a9, 0
4204497b:	44d282        	addmi	a8, a2, 0x4400
4204497e:	004892        	s8i	a9, a8, 0
42044981:	090c      	movi.n	a9, 0
42044983:	0a0c      	movi.n	a10, 0
42044985:	7062a2        	s32i	a10, a2, 0x1c0
42044988:	716292        	s32i	a9, a2, 0x1c4
4204498b:	7262a2        	s32i	a10, a2, 0x1c8
4204498e:	736292        	s32i	a9, a2, 0x1cc
42044991:	e85292        	s16i	a9, a2, 0x1d0
42044994:	6a6242        	s32i	a4, a2, 0x1a8
42044997:	6b6252        	s32i	a5, a2, 0x1ac
4204499a:	104392        	s8i	a9, a3, 16
4204499d:	01a192        	movi	a9, 0x101
420449a0:	eb5292        	s16i	a9, a2, 0x1d6
420449a3:	b8a2c2        	movi	a12, 0x2b8
420449a6:	0b0c      	movi.n	a11, 0
420449a8:	01ad      	mov.n	a10, a1
420449aa:	c3d781        	l32r	a8, 42035908 <coffee_data_plane_display_rotation_request+0x1e4> (400011e8 <memset>)
420449ad:	0008e0        	callx8	a8
420449b0:	20a482        	movi	a8, 0x420
420449b3:	190c      	movi.n	a9, 1
420449b5:	881a      	add.n	a8, a8, a1
420449b7:	08b8      	l32i.n	a11, a8, 0
420449b9:	004192        	s8i	a9, a1, 0
420449bc:	190c      	movi.n	a9, 1
420449be:	2199      	s32i.n	a9, a1, 8
420449c0:	68a1c2        	movi	a12, 0x168
420449c3:	090c      	movi.n	a9, 0
420449c5:	18c1a2        	addi	a10, a1, 24
420449c8:	3199      	s32i.n	a9, a1, 12
420449ca:	4149      	s32i.n	a4, a1, 16
420449cc:	056152        	s32i	a5, a1, 20
420449cf:	c7d281        	l32r	a8, 42036918 <coffee_data_plane_set_identity+0xf0> (400011f4 <memcpy>)
420449d2:	0008e0        	callx8	a8
420449d5:	a0a1c2        	movi	a12, 0x1a0
420449d8:	c2ca      	add.n	a12, a2, a12
420449da:	01bd      	mov.n	a11, a1
420449dc:	02ad      	mov.n	a10, a2
420449de:	201110        	or	a1, a1, a1
420449e1:	fec025        	call8	420435e4 <CoffeeShotRecorder::deliver(coffee_shot_event_t*, unsigned long long*)>
420449e4:	d74a16        	beqz	a10, 4204475c <CoffeeShotRecorder::start_shot(unsigned long long)+0xc>
420449e7:	150682        	l8ui	a8, a6, 21
420449ea:	a88c      	beqz.n	a8, 420449f8 <CoffeeShotRecorder::start_shot(unsigned long long)+0x2a8>
420449ec:	04cd      	mov.n	a12, a4
420449ee:	05dd      	mov.n	a13, a5
420449f0:	02ad      	mov.n	a10, a2
420449f2:	201110        	or	a1, a1, a1
420449f5:	fecd65        	call8	420436cc <CoffeeShotRecorder::emit_scale_update(unsigned long long)>
420449f8:	d80722        	l8ui	a2, a7, 216
420449fb:	40f220        	nsau	a2, a2
420449fe:	412520        	srli	a2, a2, 5
42044a01:	f01d      	retw.n
