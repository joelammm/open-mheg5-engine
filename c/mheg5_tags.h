/*
 * mheg5_tags.h — MHEG-5 ASN.1 平面標籤表（權威版）
 * ====================================================
 * 來源依據（三重驗證）:
 *   1. ISO/IEC 13522-5 ASN.1 DER 規範與香港 OFCA MHEG-5 Profile
 *      之深度反編譯 —— 見 docs/01_二進位反編譯報告.md
 *   2. DTVKit MHEG5 source/asn/inc/vpa1_tgs.h（Philips → Ocean Blue 譜系，
 *      與 MHEG-5 同源）—— 常數 − 2000 即線上標籤
 *   3. ETSI ES 202 184 V2.3.1（MHEG-5 Broadcast Profile）
 *      —— ApplicationClass [35][36][37][249]、set-desktop-colour [250] 全數吻合
 *
 * MHEG-5 ASN.1 特性: 全模組使用「單一平面標籤空間」（各類別屬性標籤全域唯一），
 * 因此可以平面常數表驅動整個解碼器 —— 與 DTVKit fpa1_* / vpa1_tgs 設計一致，
 * 也與 MHEG-5 標準引擎中觀察到的 130-entry 方法分派表結構相互印證。
 */
#ifndef MHEG5_TAGS_H
#define MHEG5_TAGS_H

/* ---------- ASN.1 universal tags (X.690) ---------- */
#define U_BOOLEAN     0x01
#define U_INTEGER     0x02
#define U_OCTETSTRING 0x04
#define U_NULL        0x05
#define U_ENUMERATED  0x0A
#define U_SEQUENCE    0x30
#define U_SET         0x31

/* ---------- 物件/群組類別 (檔案頂層與 Ingredient CHOICE) ----------
 * 對應 vpa1_tgs.h: APPLICATION=2000..LGROUP=2034, 標籤 = 常數-2000 */
enum mheg5_class {
    MHEG5_CLS_APPLICATION   = 0,   /* Application                 0x60/0xA0 */
    MHEG5_CLS_SCENE         = 1,   /* Scene                       0x61/0xA1 */
    MHEG5_CLS_STDID         = 2,   /* standard-identifier (群組檔頭) */
    MHEG5_CLS_STDVER        = 3,   /* standard-version           */
    MHEG5_CLS_OBJINFO       = 4,   /* object-information          */
    MHEG5_CLS_STARTUP       = 5,   /* Group/Application :OnStartUp    */
    MHEG5_CLS_CLOSEDOWN     = 6,   /* :OnCloseDown                */
    MHEG5_CLS_GCPRIO        = 7,   /* :GroupCachePriority         */
    MHEG5_CLS_ITEMS         = 8,   /* :Items                      */

    /* --- Ingredient CHOICE (群組成分) --- */
    MHEG5_CLS_RESIDENT      = 9,   /* ResidentProgram             */
    MHEG5_CLS_REMOTE        = 10,  /* RemoteProgram               */
    MHEG5_CLS_INTERCHAN     = 11,  /* InterchangedProgram         */
    MHEG5_CLS_PALETTE       = 12,  /* Palette                     */
    MHEG5_CLS_FONT          = 13,  /* Font / FontRef              */
    MHEG5_CLS_CSHAPE        = 14,  /* CursorShape                 */
    MHEG5_CLS_BOOLVAR       = 15,  /* BooleanVariable             */
    MHEG5_CLS_INTVAR        = 16,  /* IntegerVariable             */
    MHEG5_CLS_OCTVAR        = 17,  /* OctetStringVariable         */
    MHEG5_CLS_OBJVAR        = 18,  /* ObjectVariable              */
    MHEG5_CLS_CONTVAR       = 19,  /* ContentVariable             */
    MHEG5_CLS_LINK          = 20,  /* Link                        */
    MHEG5_CLS_STREAM        = 21,  /* Stream                      */
    MHEG5_CLS_BITMAP        = 22,  /* Bitmap                      */
    MHEG5_CLS_LINE          = 23,  /* Line (LineArt)              */
    MHEG5_CLS_DYNLINEART    = 24,  /* DynamicLineArt              */
    MHEG5_CLS_RECTANGLE     = 25,  /* Rectangle                   */
    MHEG5_CLS_HOTSPOT       = 26,  /* Hotspot                     */
    MHEG5_CLS_SWITCHBUTTON  = 27,  /* SwitchButton                */
    MHEG5_CLS_PUSHBUTTON    = 28,  /* PushButton                  */
    MHEG5_CLS_TEXT          = 29,  /* Text                        */
    MHEG5_CLS_ENTRYFIELD    = 30,  /* EntryField                  */
    MHEG5_CLS_HYPERTEXT     = 31,  /* HyperText (ISO 擴充)         */
    MHEG5_CLS_SLIDER        = 32,  /* Slider                      */
    MHEG5_CLS_TOKENGROUP    = 33,  /* TokenGroup                  */
    MHEG5_CLS_LISTGROUP     = 34,  /* ListGroup                   */

    /* --- Application/Scene 擴充屬性 --- */
    MHEG5_CLS_SPAWNCLOSE    = 35,  /* :OnSpawnCloseDown           */
    MHEG5_CLS_RESTART       = 36,  /* :OnRestart                  */
    MHEG5_CLS_DEFATTS       = 37,  /* :DefaultAttributes          */
    MHEG5_CLS_CHARSET       = 38,  /* :CharacterSet               */
    MHEG5_CLS_BACKCOL       = 39,  /* :BackgroundColour           */
    MHEG5_CLS_TCHOOK        = 40,  /* :TextContentHook            */
    MHEG5_CLS_TCOL          = 41,  /* :TextColour                 */
    MHEG5_CLS_DEFFONT       = 42,  /* :DefaultFont                */
    MHEG5_CLS_FONTATTS      = 43,  /* :FontAttributes             */
    MHEG5_CLS_INTPRGCHOOK   = 44,  /* :InterchangedProgramHook    */
    MHEG5_CLS_STREAMCHOOK   = 45,  /* :StreamContentHook          */
    MHEG5_CLS_BITMAPCHOOK   = 46,  /* :BitmapContentHook          */
    MHEG5_CLS_LINEARTCHOOK  = 47,  /* :LineArtContentHook         */
    MHEG5_CLS_BUTTONREFCOL  = 48,  /* :ButtonRefColour            */
    MHEG5_CLS_HIGHREFCOL    = 49,  /* :HighlightRefColour         */
    MHEG5_CLS_SLIDEREFCOL   = 50,  /* :SliderRefColour            */
    MHEG5_CLS_INEVENT       = 51,  /* Scene :InputEventRegister   */
    MHEG5_CLS_SCENECOORDS   = 52,  /* Scene :SceneCoords          */
    MHEG5_CLS_ASPECT        = 53,  /* Scene :AspectRatio          */
    MHEG5_CLS_MOVING        = 54,  /* Scene :MovingCursor         */
    MHEG5_CLS_NEXTSCN       = 55,  /* Scene :NextScene            */
    MHEG5_CLS_INITACTIVE    = 56,  /* :InitiallyActive            */
    MHEG5_CLS_CHOOK         = 57,  /* :ContentHook                */

    /* --- Visible / 共通屬性 --- */
    MHEG5_CLS_OCONTENT      = 58,  /* :OriginalContent            */
    MHEG5_CLS_SHARED        = 59,  /* :Shared                     */
    MHEG5_CLS_CONTSIZE      = 60,  /* :ContentSize                */
    MHEG5_CLS_CONTPRIO      = 61,  /* :ContentCachePriority       */
    MHEG5_CLS_LINKCOND      = 62,  /* Link :LinkCondition         */
    MHEG5_CLS_EFFECT        = 63,  /* :TransitionEffect? (保留)    */
    MHEG5_CLS_NAME          = 64,  /* :Name (保留欄位)            */
    MHEG5_CLS_INITAVAIL     = 65,  /* :InitiallyAvailable         */
    MHEG5_CLS_PRGCONTAG     = 66,  /* :ProgramContentTag          */
    MHEG5_CLS_OVALUE        = 67,  /* Variable :OriginalValue     */
    MHEG5_CLS_OBJREF        = 68,  /* :ObjectReference (保留)     */
    MHEG5_CLS_CONTREF       = 69,  /* :ContentReference           */
    MHEG5_CLS_MOVEMENTTABLE = 70,  /* :MovementTable              */
    MHEG5_CLS_TGITEMS       = 71,  /* TokenGroup :Items           */
    MHEG5_CLS_NOTOKEN       = 72,  /* TokenGroup :NoTokenActionSlots */
    MHEG5_CLS_POSITIONS     = 73,  /* :OriginalPositions          */
    MHEG5_CLS_WRAP          = 74,  /* :WrapAround (保留)          */
    MHEG5_CLS_MULTIPLE      = 75,  /* :MultipleSelection (保留)   */
    MHEG5_CLS_OBOXSIZE      = 76,  /* :OriginalBoxSize            */
    MHEG5_CLS_OPOSITION     = 77,  /* :OriginalPosition           */
    MHEG5_CLS_OPALREF       = 78,  /* :OriginalPaletteRef         */
    MHEG5_CLS_TILING        = 79,  /* :Tiling                     */
    MHEG5_CLS_OTRANS        = 80,  /* :OriginalTransparency       */
    MHEG5_CLS_BBBOX         = 81,  /* :BoundingBox (HyperText)    */
    MHEG5_CLS_OLWIDTH       = 82,  /* :OriginalLineWidth          */
    MHEG5_CLS_OLSTYLE       = 83,  /* :OriginalLineStyle          */
    MHEG5_CLS_ORLCOLOUR     = 84,  /* :OriginalRefLineColour      */
    MHEG5_CLS_ORFCOLOUR     = 85,  /* :OriginalRefFillColour      */
    MHEG5_CLS_OFONT         = 86,  /* :OriginalFont               */
    MHEG5_CLS_HJUST         = 87,  /* :OriginalHAlignment         */
    MHEG5_CLS_VJUST         = 88,  /* :OriginalVAlignment         */
    MHEG5_CLS_LINEOR        = 89,  /* :LineOrientation            */
    MHEG5_CLS_STARTCORN     = 90,  /* :StartCorner (保留)         */
    MHEG5_CLS_TEXTWRAP      = 91,  /* :TextWrap                   */
    MHEG5_CLS_MULTIPLEX     = 92,  /* :Multiplex (保留)           */
    MHEG5_CLS_STORAGE       = 93,  /* :Storage                    */
    MHEG5_CLS_LOOPING       = 94,  /* :Looping                    */
    MHEG5_CLS_AUDIO         = 95,  /* Stream :AudioComponents     */
    MHEG5_CLS_VIDEO         = 96,  /* Stream :VideoComponents     */
    MHEG5_CLS_RTGRAPHICS    = 97,  /* Stream :RTGraphicsComponents*/
    MHEG5_CLS_COMPTAG       = 98,  /* :ComponentTag               */
    MHEG5_CLS_OVOLUME       = 99,  /* :OriginalVolume             */
    MHEG5_CLS_TERMIN        = 100, /* :Termination (保留)         */
    MHEG5_CLS_ENGRESP       = 101, /* :EngineResponse (保留)      */
    MHEG5_CLS_ORIENTATION   = 102, /* Slider :Orientation         */
    MHEG5_CLS_MAXVAL        = 103, /* Slider :MaxValue            */
    MHEG5_CLS_MINVAL        = 104, /* Slider :MinValue            */
    MHEG5_CLS_INITVAL       = 105, /* Slider :InitialValue        */
    MHEG5_CLS_INITPOR       = 106, /* Slider :InitialPortion      */
    MHEG5_CLS_STEPSIZE      = 107, /* Slider :StepSize            */
    MHEG5_CLS_SLSTYLE       = 108, /* Slider :SliderStyle         */
    MHEG5_CLS_INPUTTYPE     = 109, /* EntryField :InputType       */
    MHEG5_CLS_CHARLIST      = 110, /* EntryField :CharList        */
    MHEG5_CLS_OBSCURED      = 111, /* EntryField :Obscured        */
    MHEG5_CLS_MAXLEN        = 112, /* EntryField :MaxLength       */
    MHEG5_CLS_OLABEL        = 113, /* Button :OriginalLabel       */
    MHEG5_CLS_BSTYLE        = 114, /* Button :ButtonStyle         */
};

/* ---------- 基本動作 (vpa1_tgs.h: ACTIVATE=2115..UNLOCKSCREEN=2224) ---------- */
enum mheg5_action {
    MHEG5_ACT_ACTIVATE              = 115,
    MHEG5_ACT_ADD                   = 116,
    MHEG5_ACT_ADDITEM               = 117,
    MHEG5_ACT_APPEND                = 118,
    MHEG5_ACT_BRINGTOFRONT          = 119,
    MHEG5_ACT_CALL                  = 120,
    MHEG5_ACT_CALLACTIONSLOT        = 121,
    MHEG5_ACT_CLEAR                 = 122,
    MHEG5_ACT_CLONE                 = 123,
    MHEG5_ACT_CLOSECONNECTION       = 124,
    MHEG5_ACT_DEACTIVATE            = 125,
    MHEG5_ACT_DELITEM               = 126,
    MHEG5_ACT_DESELECT              = 127,
    MHEG5_ACT_DESELECTITEM          = 128,
    MHEG5_ACT_DIVIDE                = 129,
    MHEG5_ACT_DRAWARC               = 130,
    MHEG5_ACT_DRAWLINE              = 131,
    MHEG5_ACT_DRAWOVAL              = 132,
    MHEG5_ACT_DRAWPOLYGON           = 133,
    MHEG5_ACT_DRAWPOLYLINE          = 134,
    MHEG5_ACT_DRAWRECTANGLE         = 135,
    MHEG5_ACT_DRAWSECTOR            = 136,
    MHEG5_ACT_FORK                  = 137,
    MHEG5_ACT_GETAVAILABILITYSTATUS = 138,
    MHEG5_ACT_GETBOXSIZE            = 139,
    MHEG5_ACT_GETCELLITEM           = 140,
    MHEG5_ACT_GETCURSORPOSITION     = 141,
    MHEG5_ACT_GETENGINESUPPORT      = 142,
    MHEG5_ACT_GETENTRYPOINT         = 143,
    MHEG5_ACT_GETFILLCOLOUR         = 144,
    MHEG5_ACT_GETFIRSTITEM          = 145,
    MHEG5_ACT_GETHIGHLIGHTSTATUS    = 146,
    MHEG5_ACT_GETINTERACTIONSTATUS  = 147,
    MHEG5_ACT_GETITEMSTATUS         = 148,
    MHEG5_ACT_GETLABEL              = 149,
    MHEG5_ACT_GETLASTANCHORFIRED    = 150,
    MHEG5_ACT_GETLINECOLOUR         = 151,
    MHEG5_ACT_GETLINESTYLE          = 152,
    MHEG5_ACT_GETLINEWIDTH          = 153,
    MHEG5_ACT_GETLISTITEM           = 154,
    MHEG5_ACT_GETLISTSIZE           = 155,
    MHEG5_ACT_GETOVERWRITEMODE      = 156,
    MHEG5_ACT_GETPORTION            = 157,
    MHEG5_ACT_GETPOSITION           = 158,
    MHEG5_ACT_GETRUNNINGSTATUS      = 159,
    MHEG5_ACT_GETSELECTIONSTATUS    = 160,
    MHEG5_ACT_GETSLIDERVALUE        = 161,
    MHEG5_ACT_GETTEXTCONTENT        = 162,
    MHEG5_ACT_GETTEXTDATA           = 163,
    MHEG5_ACT_GETTOKENPOSITION      = 164,
    MHEG5_ACT_GETVOLUME             = 165,
    MHEG5_ACT_LAUNCH                = 166,
    MHEG5_ACT_LOCKSCREEN            = 167,
    MHEG5_ACT_MODULO                = 168,
    MHEG5_ACT_MOVE                  = 169,
    MHEG5_ACT_MOVETO                = 170,
    MHEG5_ACT_MULTIPLY              = 171,
    MHEG5_ACT_OPENCONNECTION        = 172,
    MHEG5_ACT_PRELOAD               = 173,
    MHEG5_ACT_PUTBEFORE             = 174,
    MHEG5_ACT_PUTBEHIND             = 175,
    MHEG5_ACT_QUIT                  = 176,
    MHEG5_ACT_READPERSISTENT        = 177,
    MHEG5_ACT_RUN                   = 178,
    MHEG5_ACT_SCALEBITMAP           = 179,
    MHEG5_ACT_SCALEVIDEO            = 180,
    MHEG5_ACT_SCROLLITEMS           = 181,
    MHEG5_ACT_SELECT                = 182,
    MHEG5_ACT_SELECTITEM            = 183,
    MHEG5_ACT_SENDEVENT             = 184,
    MHEG5_ACT_SENDTOBACK            = 185,
    MHEG5_ACT_SETBOXSIZE            = 186,
    MHEG5_ACT_SETCACHEPRIORITY      = 187,
    MHEG5_ACT_SETCOUNTERENDPOSITION = 188,
    MHEG5_ACT_SETCOUNTERPOSITION    = 189,
    MHEG5_ACT_SETCOUNTERTRIGGER     = 190,
    MHEG5_ACT_SETCURSORPOSITION     = 191,
    MHEG5_ACT_SETCURSORSHAPE        = 192,
    MHEG5_ACT_SETDATA               = 193,
    MHEG5_ACT_SETENTRYPOINT         = 194,
    MHEG5_ACT_SETFILLCOLOUR         = 195,
    MHEG5_ACT_SETFIRSTITEM          = 196,
    MHEG5_ACT_SETFONTREF            = 197,
    MHEG5_ACT_SETHIGHLIGHTSTATUS    = 198,
    MHEG5_ACT_SETINTERACTIONSTATUS  = 199,
    MHEG5_ACT_SETLABEL              = 200,
    MHEG5_ACT_SETLINECOLOUR         = 201,
    MHEG5_ACT_SETLINESTYLE          = 202,
    MHEG5_ACT_SETLINEWIDTH          = 203,
    MHEG5_ACT_SETOVERWRITEMODE      = 204,
    MHEG5_ACT_SETPALETTEREF         = 205,
    MHEG5_ACT_SETPORTION            = 206,
    MHEG5_ACT_SETPOSITION           = 207,
    MHEG5_ACT_SETSLIDERVALUE        = 208,
    MHEG5_ACT_SETSPEED              = 209,
    MHEG5_ACT_SETTIMER              = 210,
    MHEG5_ACT_SETTRANSPARENCY       = 211,
    MHEG5_ACT_SETVARIABLE           = 212,
    MHEG5_ACT_SETVOLUME             = 213,
    MHEG5_ACT_SPAWN                 = 214,
    MHEG5_ACT_STEP                  = 215,
    MHEG5_ACT_STOP                  = 216,
    MHEG5_ACT_STOREPERSISTENT       = 217,
    MHEG5_ACT_SUBTRACT              = 218,
    MHEG5_ACT_TESTVARIABLE          = 219,
    MHEG5_ACT_TOGGLE                = 220,
    MHEG5_ACT_TOGGLEITEM            = 221,
    MHEG5_ACT_TRANSITIONTO          = 222,
    MHEG5_ACT_UNLOAD                = 223,
    MHEG5_ACT_UNLOCKSCREEN          = 224,
    /* MHEG-5 v1.06 增補 */
    MHEG5_ACT_SETBACKGROUNDCOLOUR   = 237,
    MHEG5_ACT_SETCELLPOSITION       = 238,
    MHEG5_ACT_SETINPUTREGISTER      = 239,
    MHEG5_ACT_SETTEXTCOLOUR         = 240,
    MHEG5_ACT_SETFONTATTRIBUTES     = 241,
    MHEG5_ACT_SETVIDEODECODEOFFSET  = 242,
    MHEG5_ACT_GETVIDEODECODEOFFSET  = 243,
    MHEG5_ACT_GETFOCUSPOSITION      = 244,
    MHEG5_ACT_SETFOCUSPOSITION      = 245,
    MHEG5_ACT_SETBITMAPDECODEOFFSET = 246,
    MHEG5_ACT_GETBITMAPDECODEOFFSET = 247,
    MHEG5_ACT_SETSLIDERPARAMETERS   = 248,
    /* D-Book 6.1 增補 */
    MHEG5_ACT_SETDESKTOPCOLOUR      = 250,
    MHEG5_ACT_GETCOUNTERPOSITION    = 251,
    MHEG5_ACT_GETCOUNTERMAXPOSITION = 252,
    /* CI+ 1.3 */
    MHEG5_ACT_SETINPUTMASK          = 254,
};

/* ---------- Link 條件與事件 (vpa1_tgs.h: EVENTSOURCE=2300..) ---------- */
enum mheg5_event_tag {
    MHEG5_TG_EVENTSOURCE = 300,   /* LinkCondition :event-source   */
    MHEG5_TG_EVENTTYPE   = 301,   /* LinkCondition :event-type     */
    MHEG5_TG_EVENTDATA   = 333,   /* LinkCondition :event-data     */
};

/* 事件類型 —— 平面標籤空間 [302..332]
 * 解碼器同時接受「上下文標籤形式」(標準平面標籤) 與「ENUMERATED 小整數形式」，
 * 兩者皆映射到下表。本引擎之編碼器輸出前者。 */
enum mheg5_event_type {
    MHEG5_EVT_IS_AVAILABLE        = 302,  /* content-available      */
    MHEG5_EVT_CONTENT_AVAILABLE   = 303,
    MHEG5_EVT_IS_DESTROYED        = 304,
    MHEG5_EVT_IS_RUNNING          = 305,
    MHEG5_EVT_IS_STOPPED          = 306,
    MHEG5_EVT_USER_INPUT          = 307,  /* UserInput              */
    MHEG5_EVT_ANCHOR_FIRED        = 308,
    MHEG5_EVT_TIMER_FIRED         = 309,
    MHEG5_EVT_ASYNCHRONOUS_STATUS = 310,
    MHEG5_EVT_INTERACTION_COMPLETED = 311,
    MHEG5_EVT_TOKEN_FROM          = 312,
    MHEG5_EVT_TOKEN_TO            = 313,
    MHEG5_EVT_STREAM_EVENT        = 314,
    MHEG5_EVT_STREAM_PLAYING      = 315,
    MHEG5_EVT_STREAM_STOPPED      = 316,
    MHEG5_EVT_COUNTER_TRIGGER     = 317,
    MHEG5_EVT_HIGHLIGHT_ON        = 318,
    MHEG5_EVT_HIGHLIGHT_OFF       = 319,
    MHEG5_EVT_CURSOR_IN           = 320,
    MHEG5_EVT_CURSOR_OUT          = 321,
    MHEG5_EVT_IS_SELECTED         = 322,
    MHEG5_EVT_IS_DESELECTED       = 323,
    MHEG5_EVT_TEST_EVENT          = 324,
    MHEG5_EVT_FIRST_PRESENTED     = 325,
    MHEG5_EVT_LAST_PRESENTED      = 326,
    MHEG5_EVT_HEAD_ITEM           = 327,
    MHEG5_EVT_TAIL_ITEM           = 328,
    MHEG5_EVT_ITEM_SELECTED       = 329,
    MHEG5_EVT_ITEM_DESELECTED     = 330,
    MHEG5_EVT_ENTRY_FULL          = 331,
    MHEG5_EVT_ENGINE_EVENT        = 332,
};

/* 動作參數常用標籤 (vpa1_tgs.h: GBOOL=2225..INDIRECT=2236) */
enum mheg5_param_tag {
    MHEG5_TG_GBOOL     = 225,  /* generic-boolean      */
    MHEG5_TG_GINT      = 226,  /* generic-integer      */
    MHEG5_TG_GOSTRING  = 227,  /* generic-octet-string */
    MHEG5_TG_GOBJREF   = 228,  /* generic-object-ref   */
    MHEG5_TG_GCONTREF  = 229,  /* generic-content-ref  */
    MHEG5_TG_NEWCOLIND = 230,  /* new-colour-index     */
    MHEG5_TG_NEWABSCOL = 231,  /* new-abs-colour       */
    MHEG5_TG_NEWFONTNAME = 232,
    MHEG5_TG_NEWFONTREF  = 233,
    MHEG5_TG_NEWCSIZE    = 234,
    MHEG5_TG_NEWCPRIO    = 235,
    MHEG5_TG_INDIRECT    = 236,
};

/* 對齊/滑桿/輸入等列舉 (vpa1_tgs.h: START=1..PROPORT=2344) */
enum mheg5_misc {
    MHEG5_MISC_START    = 1,
    MHEG5_MISC_END      = 43,
    MHEG5_MISC_CENTRE   = 44,
    MHEG5_MISC_JUSTIFIED = 45,
    MHEG5_MISC_VERT     = 46,
    MHEG5_MISC_HORIZ    = 47,
    MHEG5_MISC_UL       = 48,
    MHEG5_MISC_UR       = 49,
    MHEG5_MISC_LL       = 50,
    MHEG5_MISC_LR       = 51,
};

#endif /* MHEG5_TAGS_H */
