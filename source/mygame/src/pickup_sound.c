/*
 * pickup_sound.c -- the sound of taking a shield or a smoke grenade: the game's own item pickup sound.
 * Included by game_patches.c before armor.c and smoke.c.
 */
/* The game's own item pickup sound (the "Ammo picked up" case of the pickup handler sub_001188A0: event 0x78D1DF3D at the
 * player). The same sound object the handler builds on its stack is built here on guest scratch, offsets as in the handler. */
extern void sub_00141AF0(void);
extern void sub_00149EB0(void);
static void pickup_game_sound(void)
{
    StSave sv;
    uint32_t pl = MEM32(0x3E8D08), F, i;
    if (pl < 0x80000000u || pl >= 0x84000000u)
        return;
    st_save(&sv);
    F = (sv.esp - 0x400u) & ~0xFu;
    for (i = 0; i < 0x180; i += 4)
        MEM32(F + i) = 0;
    g_ebx = 0;
    g_esi = pl + 0x30;
    g_edi = 0x2FFA54;
    g_ebp = F + 0x200;
    g_eax = 1;
    esp = F;
    PUSH32(esp, g_esi);
    MEM32(F - 4 + 0x68) = 0x30BC64;
    MEM32(F - 4 + 0x3C) = 0x2FF9EC;
    MEM32(F - 4 + 0x60) = MEM32(0x2FE99C);
    MEM32(F - 4 + 0x90) = 1;
    MEM32(F - 4 + 0x98) = MEM32(0x2FE99C);
    MEM32(F - 4 + 0x9C) = 1;
    MEM32(F - 4 + 0xA0) = MEM32(0x2FE99C);
    MEM32(F - 4 + 0x18) = 0x2FFA54;
    MEM32(F - 4 + 0x20) = 0x2FF02C;
    g_ecx = F - 4 + 0x18;
    PUSH32(esp, 0x00118E53u); RECOMP_ABI_CALL(0x00141AF0u, sub_00141AF0);
    esp = F;
    MEM32(F + 0x3C) = F + 0x14;
    MEM32(F + 0x58) = 0x78D1DF3D;
    g_ecx = F + 0x38;
    PUSH32(esp, 0x00118E6Cu); RECOMP_ABI_CALL(0x00149EB0u, sub_00149EB0);
    esp = F;
    MEM32(F + 0x14) = 0x2FFA54;
    if (MEM32(F + 0x20)) {
        MEM32(F + 0x1C) = 0x2FEC40;
        PUSH32(esp, F + 0x1C);
        PUSH32(esp, 0x00118E8Eu); RECOMP_ABI_CALL(0x0012F650u, sub_0012F650);
    }
    st_load(&sv);
}

/* 0 = the shield, 1 = the smoke grenade: both the same */
static void pickup_sound(int kind)
{
    (void)kind;
    pickup_game_sound();
}
