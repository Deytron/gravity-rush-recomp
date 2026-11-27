# Portions derived from Vita3K (https://github.com/Vita3K/Vita3K)
# Copyright (C) Vita3K team, licensed GPL-2.0-or-later. USSE instruction bit patterns and field names are taken from Vita3K
# (vita3k/shader/src/usse_translator_entry.cpp).
# This file is distributed under GPL-2.0-or-later (see LICENSE and THIRD_PARTY_NOTICES.md).
"""USSE instruction encoding table (64-bit words). Field letters are per-pattern; see decode().
Order = match priority."""
PATTERNS = [
    ('vmad2', '00000dpps-ry-cbawwwineeeemmookttffgghhhhhhzzjjllllllqqqqqquuuuuu'),
    ('v32nmad', '00001pppsrrydcbawwwwneeeemmoiittkkllffffffzzzzzzzggghhhhhhjjjjjj'),
    ('v16nmad', '00010pppsrrydcbawwwwneeeemmoiittkkllffffffzzzzzzzggghhhhhhjjjjjj'),
    ('vmad', '00011pppsg1oderaaittnwwwwcbfhzkkjjllmmmmmmqqqquuuuvvxyAAAABBBBBB'),
    ('vdp', '00011pppsc0oderaagttnwwwwbflllkkhhiijjjjjjzzzzmmmqqqyyyxxxuuuuuu'),
    ('vdual', '0010cgsskdtpuuuunaaalriiiiwwwwmmffeebbbbbbbooohhjqvvxxyyyzzzzzzz'),
    ('vcomp', '00110pppsddyenr-aaaaobbccmmff-ttkk--ggggggg-------hhhhhhh---wwww'),
    ('vmov', '00111pppstrydecbmmaanoooiwwwwkllffgghhhhjjjjjjqqqqqquuuuuuvvvvvv'),
    ('vpck', '01000pppsnuydercaaaaffftttmmmmbbkkllgggggggoohiijjqqqqqqvwwwwwwx'),
    ('vtst', '01001ppps-oydrceavttiizzmhhhnnbbkkffgggggggwlluuuujjjjjjjqqqqqqq'),
    ('vtstmsk', '01111ppps-oydtrcevuuiizzm-aa--bbnnkkfffffffwllgggghhhhhhhjjjjjjj'),
    ('vbw', '01ooopppsnrydecxaaaaittttthhbwkkffggjjjjjjjlllllllmmmmmmmqqqqqqq'),
    ('sop2', '10000ppcsnaaderbmooofllggghhhittkkjjqqqqqqquvvwwxyzzzzzzzAAAAAAA'),
    ('sop2m', '10010ppmsnccderbowwwwaalllfff-ttkkgguuuuuuu-------hhhhhhhiiiiiii'),
    ('sop3', '10001ppcsnooderbmallfgghhhiiikttjjqquuuuuuuvvvvvvvwwwwwwwxxxxxxx'),
    ('i8mad', '10011ppcsneedarbmtttuolfghijkqvvwwxxyyyyyyyzzzzzzzAAAAAAABBBBBBB'),
    ('i16mad', '10100ppasnredbck-tttmmffoolhhgiijjqquuuuuuuvvvvvvvwwwwwwwxxxxxxx'),
    ('i32mad', '10101pps-nrcdeba0tttif00yy000kgghhjjlllllllmmmmmmmoooooooqqqqqqq'),
    ('illegal22', '10110-----------------------------------------------------------'),
    ('illegal23', '10111-----------------------------------------------------------'),
    ('illegal24', '11000-----------------------------------------------------------'),
    ('i8mad2', '11001-----------------------------------------------------------'),
    ('i32mad2', '11010ppp-nssdercbooo00iga0000kttffhhjjjjjjjlllllllmmmmmmmqqqqqqq'),
    ('illegal27', '11011-----------------------------------------------------------'),
    ('smp', '11100pppsn-ymrceffaaddlltbbggkhhiijjoooooooqqqqqqquuuuuuuvvvvvvv'),
    ('phas', '11111010s100eirc--matwwwppppppppbbnn--------xxxxxxoooooooddddddd'),
    ('nop', '11111----000-----------101--------------------------------------'),
    ('br', '11111ppps000e-----wynba00r----------------iloooooooooooooooooooo'),
    ('smlsi', '11111010--01-n--ttttppppssssdrcieeeeeeeeaaaaaaaabbbbbbbbffffffff'),
    ('smbo', '11111011--01-n--ddddddddddddssssssssssssrrrrrrrrrrrrcccccccccccc'),
    ('kill', '11111001--11000000000pp0000001101111----------------------------'),
    ('limm', '11111100sn10deiiiiiipppmmmmm--tt----uuuuuuuvvvvvvvvvvvvvvvvvvvvv'),
    ('depthf', '11111011s-11recb----npp---tffa--kkddggggggghhhhhhhiiiiiiijjjjjjj'),
    ('spec', '11111----scc----------------------------------------------------'),
    ('vldst', '111oopppsnmycrbakkkkddeetgffihjlqquuvvvvvvvwwwwwwwxxxxxxxzzzzzzz'),
]

def _compile():
    out = []
    for name, bits in PATTERNS:
        mask = exp = 0
        runs = []
        prev = None; cur = None
        for i, ch in enumerate(bits):
            pos = 63 - i
            if ch in '01-':
                prev = None
                if ch != '-':
                    mask |= 1 << pos
                    if ch == '1': exp |= 1 << pos
                continue
            if ch != prev:
                cur = [0, pos, 0]   # mask, shift(lowest bit pos), width
                runs.append(cur)
            cur[0] |= 1 << pos; cur[1] = pos; cur[2] += 1
            prev = ch
        out.append((name, mask, exp, runs))
    return out
TABLE = _compile()

def decode(w):
    """-> (name, {fieldname: value}) using handler parameter names from FIELD_NAMES"""
    for name, mask, exp, runs in TABLE:
        if w & mask == exp:
            return name, {n: (w & r[0]) >> r[1] for n, r in zip(FIELD_NAMES[name], runs)}
    return None, {}

FIELD_NAMES = {
    'vmad2': ['dat_fmt', 'pred', 'skipinv', 'src0_swiz_bits2', 'syncstart', 'src0_abs', 'src1_bank_ext', 'src2_bank_ext', 'src2_swiz', 'src1_swiz_bit2', 'nosched', 'dest_mask', 'src1_mod', 'src2_mod', 'src0_bank', 'dest_bank', 'src1_bank', 'src2_bank', 'dest_n', 'src1_swiz_bits01', 'src0_swiz_bits01', 'src0_n', 'src1_n', 'src2_n'],
    'v32nmad': ['pred', 'skipinv', 'src1_swiz_10_11', 'syncstart', 'dest_bank_ext', 'src1_swiz_9', 'src1_bank_ext', 'src2_bank_ext', 'src2_swiz', 'nosched', 'dest_mask', 'src1_mod', 'src2_mod', 'src1_swiz_7_8', 'dest_bank_sel', 'src1_bank_sel', 'src2_bank_sel', 'dest_n', 'src1_swiz_0_6', 'op2', 'src1_n', 'src2_n'],
    'v16nmad': ['pred', 'skipinv', 'src1_swiz_10_11', 'syncstart', 'dest_bank_ext', 'src1_swiz_9', 'src1_bank_ext', 'src2_bank_ext', 'src2_swiz', 'nosched', 'dest_mask', 'src1_mod', 'src2_mod', 'src1_swiz_7_8', 'dest_bank_sel', 'src1_bank_sel', 'src2_bank_sel', 'dest_n', 'src1_swiz_0_6', 'op2', 'src1_n', 'src2_n'],
    'vmad': ['pred', 'skipinv', 'gpi1_swiz_ext', 'opcode2', 'dest_use_bank_ext', 'end', 'src1_bank_ext', 'repeat_mode', 'gpi0_abs', 'repeat_count', 'nosched', 'write_mask', 'src1_neg', 'src1_abs', 'gpi1_neg', 'gpi1_abs', 'gpi0_swiz_ext', 'dest_bank', 'src1_bank', 'gpi0_n', 'dest_n', 'gpi0_swiz', 'gpi1_swiz', 'gpi1_n', 'gpi0_neg', 'src1_swiz_ext', 'src1_swiz', 'src1_n'],
    'vdp': ['pred', 'skipinv', 'clip_plane_enable', 'opcode2', 'dest_use_bank_ext', 'end', 'src1_bank_ext', 'repeat_mode', 'gpi0_abs', 'repeat_count', 'nosched', 'write_mask', 'src1_neg', 'src1_abs', 'clip_plane_n', 'dest_bank', 'src1_bank', 'gpi0_n', 'dest_n', 'gpi0_swiz', 'src1_swiz_w', 'src1_swiz_z', 'src1_swiz_y', 'src1_swiz_x', 'src1_n'],
    'vdual': ['comp_count_type', 'gpi1_neg', 'sv_pred', 'skipinv', 'dual_op1_ext_vec3_or_has_w_vec4', 'type_f16', 'gpi1_swizz_ext', 'unified_store_swizz', 'unified_store_neg', 'dual_op1', 'dual_op2_ext', 'prim_ustore', 'gpi0_swizz', 'gpi1_swizz', 'prim_dest_bank', 'unified_store_slot_bank', 'prim_dest_num_gpi_case', 'prim_dest_num', 'dual_op2', 'src_config', 'gpi2_slot_num_bit_1', 'gpi2_slot_num_bit_0_or_unified_store_abs', 'gpi1_slot_num', 'gpi0_slot_num', 'write_mask_non_gpi', 'unified_store_slot_num'],
    'vcomp': ['pred', 'skipinv', 'dest_type', 'syncstart', 'dest_bank_ext', 'end', 'src1_bank_ext', 'repeat_count', 'nosched', 'op2', 'src_type', 'src1_mod', 'src_comp', 'dest_bank', 'src1_bank', 'dest_n', 'src1_n', 'write_mask'],
    'vmov': ['pred', 'skipinv', 'test_bit_2', 'src0_comp_sel', 'syncstart', 'dest_bank_ext', 'end_or_src0_bank_ext', 'src1_bank_ext', 'src2_bank_ext', 'move_type', 'repeat_count', 'nosched', 'move_data_type', 'test_bit_1', 'src0_swiz', 'src0_bank_sel', 'dest_bank_sel', 'src1_bank_sel', 'src2_bank_sel', 'dest_mask', 'dest_n', 'src0_n', 'src1_n', 'src2_n'],
    'vpck': ['pred', 'skipinv', 'nosched', 'unknown', 'syncstart', 'dest_bank_ext', 'end', 'src1_bank_ext', 'src2_bank_ext', 'repeat_count', 'src_fmt', 'dest_fmt', 'dest_mask', 'dest_bank_sel', 'src1_bank_sel', 'src2_bank_sel', 'dest_n', 'comp_sel_3', 'scale', 'comp_sel_1', 'comp_sel_2', 'src1_n', 'comp0_sel_bit1', 'src2_n', 'comp_sel_0_bit0'],
    'vtst': ['pred', 'skipinv', 'onceonly', 'syncstart', 'dest_ext', 'src1_neg', 'src1_ext', 'src2_ext', 'prec', 'src2_vscomp', 'rpt_count', 'sign_test', 'zero_test', 'test_crcomb_and', 'chan_cc', 'pdst_n', 'dest_bank', 'src1_bank', 'src2_bank', 'dest_n', 'test_wben', 'alu_sel', 'alu_op', 'src1_n', 'src2_n'],
    'vtstmsk': ['pred', 'skipinv', 'onceonly', 'syncstart', 'dest_ext', 'test_flag_2', 'src1_ext', 'src2_ext', 'prec', 'src2_vscomp', 'rpt_count', 'sign_test', 'zero_test', 'test_crcomb_and', 'tst_mask_type', 'dest_bank', 'src1_bank', 'src2_bank', 'dest_n', 'test_wben', 'alu_sel', 'alu_op', 'src1_n', 'src2_n'],
    'vbw': ['op1', 'pred', 'skipinv', 'nosched', 'repeat_sel', 'sync_start', 'dest_ext', 'end', 'src1_ext', 'src2_ext', 'repeat_count', 'src2_invert', 'src2_rot', 'src2_exth', 'op2', 'bitwise_partial', 'dest_bank', 'src1_bank', 'src2_bank', 'dest_n', 'src2_sel', 'src1_n', 'src2_n'],
    'sop2': ['pred', 'cmod1', 'skipinv', 'nosched', 'asel1', 'dest_bank_ext', 'end', 'src1_bank_ext', 'src2_bank_ext', 'cmod2', 'count', 'amod1', 'asel2', 'csel1', 'csel2', 'amod2', 'dest_bank', 'src1_bank', 'src2_bank', 'dest_n', 'src1_mod', 'cop', 'aop', 'asrc1_mod', 'dest_mod', 'src1_n', 'src2_n'],
    'sop2m': ['pred', 'mod1', 'skipinv', 'nosched', 'cop', 'destbankext', 'end', 'src1bankext', 'src2bankext', 'mod2', 'wmask', 'aop', 'sel1', 'sel2', 'destbank', 'src1bank', 'src2bank', 'destnum', 'src1num', 'src2num'],
    'sop3': ['pred', 'cmod1', 'skipinv', 'nosched', 'cop', 'destbext', 'end', 'src1bext', 'src2bext', 'cmod2', 'amod1', 'asel1', 'dmod', 'aop', 'csel1', 'csel2', 'src0bank', 'destbank', 'src1bank', 'src2bank', 'destn', 'src0n', 'src1n', 'src2n'],
    'i8mad': ['pred', 'cmod1', 'skipinv', 'nosched', 'csel0', 'dest_bank_ext', 'end', 'src1_bank_ext', 'src2_bank_ext', 'cmod2', 'repeat_count', 'saturated', 'cmod0', 'asel0', 'amod2', 'amod1', 'amod0', 'csel1', 'csel2', 'src0_neg', 'src0_bank', 'dest_bank', 'src1_bank', 'src2_bank', 'dest_num', 'src0_num', 'src1_num', 'src2_num'],
    'i16mad': ['pred', 'abs', 'skipinv', 'nosched', 'src2_neg', 'sel1h_upper8', 'dest_bank_ext', 'end', 'src1_bank_ext', 'src2_bank_ext', 'repeat_count', 'mode', 'src2_format', 'src1_format', 'sel2h_upper8', 'or_shift', 'src0_bank', 'dest_bank', 'src1_bank', 'src2_bank', 'dest_n', 'src0_n', 'src1_n', 'src2_n'],
    'i32mad': ['pred', 'src0_high', 'nosched', 'src1_high', 'src2_high', 'dest_bank_ext', 'end', 'src1_bank_ext', 'src2_bank_ext', 'repeat_count', 'is_signed', 'is_sat', 'src2_type', 'src0_bank', 'dest_bank', 'src1_bank', 'src2_bank', 'dest_n', 'src0_n', 'src1_n', 'src2_n'],
    'illegal22': [],
    'illegal23': [],
    'illegal24': [],
    'i8mad2': [],
    'i32mad2': ['pred', 'nosched', 'sn', 'dest_bank_ext', 'end', 'src1_bank_ext', 'src2_bank_ext', 'src0_bank_ext', 'count', 'is_signed', 'negative_src1', 'negative_src2', 'src0_bank', 'dest_bank', 'src1_bank', 'src2_bank', 'dest_n', 'src0_n', 'src1_n', 'src2_n'],
    'illegal27': [],
    'smp': ['pred', 'skipinv', 'nosched', 'syncstart', 'minpack', 'src0_ext', 'src1_ext', 'src2_ext', 'fconv_type', 'mask_count', 'dim', 'lod_mode', 'dest_use_pa', 'sb_mode', 'src0_type', 'src0_bank', 'drc_sel', 'src1_bank', 'src2_bank', 'dest_n', 'src0_n', 'src1_n', 'src2_n'],
    'phas': ['sprvv', 'end', 'imm', 'src1_bank_ext', 'src2_bank_ext', 'mode', 'rate_hi', 'rate_lo_or_nosched', 'wait_cond', 'temp_count', 'src1_bank', 'src2_bank', 'exe_addr_high', 'src1_n_or_exe_addr_mid', 'src2_n_or_exe_addr_low'],
    'nop': [],
    'br': ['pred', 'syncend', 'exception', 'pwait', 'sync_ext', 'nosched', 'br_monitor', 'save_link', 'br_type', 'any_inst', 'all_inst', 'br_off'],
    'smlsi': ['nosched', 'temp_limit', 'pa_limit', 'sa_limit', 'dest_inc_mode', 'src0_inc_mode', 'src1_inc_mode', 'src2_inc_mode', 'dest_inc', 'src0_inc', 'src1_inc', 'src2_inc'],
    'smbo': ['nosched', 'dest_offset', 'src0_offset', 'src1_offset', 'src2_offset'],
    'kill': ['pred'],
    'limm': ['skipinv', 'nosched', 'dest_bank_ext', 'end', 'imm_value_bits26to31', 'pred', 'imm_value_bits21to25', 'dest_bank', 'dest_num', 'imm_value_first_21bits'],
    'depthf': ['sync', 'src0_bank_ext', 'end', 'src1_bank_ext', 'src2_bank_ext', 'nosched', 'pred', 'two_sided', 'feedback', 'src0_bank', 'src1_bank', 'src2_bank', 'dest_n', 'src0_n', 'src1_n', 'src2_n'],
    'spec': ['special', 'category'],
    'vldst': ['op1', 'pred', 'skipinv', 'nosched', 'moe_expand', 'sync_start', 'cache_ext', 'src0_bank_ext', 'src1_bank_ext', 'src2_bank_ext', 'mask_count', 'addr_mode', 'mode', 'dest_bank_primattr', 'range_enable', 'data_type', 'increment_or_decrement', 'src0_bank', 'cache_by_pass12', 'drc_sel', 'src1_bank', 'src2_bank', 'dest_n', 'src0_n', 'src1_n', 'src2_n'],
}
