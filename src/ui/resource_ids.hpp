#pragma once

namespace oaiof {

// Resource IDs
constexpr int IDI_APP_ICON         = 101;

// Menu & Accelerator Command IDs
constexpr int IDM_FILE_NEW         = 1001;
constexpr int IDM_FILE_OPEN        = 1002;
constexpr int IDM_FILE_SAVE        = 1003;
constexpr int IDM_FILE_SAVE_AS     = 1004;
constexpr int IDM_FILE_EXPORT_PDF  = 1005;
constexpr int IDM_FILE_CONVERT     = 1006;
constexpr int IDM_FILE_CLOSE_TAB   = 1007;
constexpr int IDM_FILE_EXIT        = 1008;

constexpr int IDM_EDIT_UNDO        = 1101;
constexpr int IDM_EDIT_REDO        = 1102;
constexpr int IDM_EDIT_CUT         = 1103;
constexpr int IDM_EDIT_COPY        = 1104;
constexpr int IDM_EDIT_PASTE       = 1105;
constexpr int IDM_EDIT_SELECT_ALL  = 1106;
constexpr int IDM_EDIT_FIND        = 1107;

constexpr int IDM_FMT_BOLD         = 1201;
constexpr int IDM_FMT_ITALIC       = 1202;
constexpr int IDM_FMT_UNDERLINE    = 1203;
constexpr int IDM_FMT_STRIKE       = 1204;
constexpr int IDM_FMT_COLOR        = 1205;
constexpr int IDM_FMT_HIGHLIGHT    = 1206;
constexpr int IDM_FMT_CLEAR        = 1207;
constexpr int IDM_FMT_ALIGN_LEFT   = 1208;
constexpr int IDM_FMT_ALIGN_CENTER = 1209;
constexpr int IDM_FMT_ALIGN_RIGHT  = 1210;
constexpr int IDM_FMT_ALIGN_JUSTIFY= 1211;
constexpr int IDM_FMT_BULLET       = 1212;
constexpr int IDM_FMT_NUMBERED     = 1213;

constexpr int IDM_VIEW_ZOOM_IN     = 1301;
constexpr int IDM_VIEW_ZOOM_OUT    = 1302;
constexpr int IDM_VIEW_ZOOM_RESET  = 1303;

constexpr int IDM_TOOLS_CONVERT    = 1401;
constexpr int IDM_TOOLS_STATS      = 1402;
constexpr int IDM_HELP_ABOUT       = 1501;

// Toolbar & Tab Child Controls
constexpr int IDC_TAB_CTRL         = 2001;
constexpr int IDC_BTN_TAB_NEW      = 2002;
constexpr int IDC_BTN_TAB_CLOSE    = 2003;
constexpr int IDC_STATUSBAR        = 2004;
constexpr int IDC_COMBO_HEADING    = 2101;
constexpr int IDC_COMBO_FONT       = 2102;
constexpr int IDC_COMBO_SIZE       = 2103;
constexpr int IDC_RICHEDIT_BASE    = 3000;

// Find & Replace Dialog Controls
constexpr int IDC_FIND_TEXT        = 4001;
constexpr int IDC_REPLACE_TEXT     = 4002;
constexpr int IDC_FIND_CASE        = 4003;
constexpr int IDC_BTN_FIND_NEXT    = 4004;
constexpr int IDC_BTN_REPLACE_ONE  = 4005;
constexpr int IDC_BTN_REPLACE_ALL  = 4006;
constexpr int IDC_FIND_STATUS      = 4007;

// Format Converter Dialog Controls
constexpr int IDC_CONV_RADIO_CUR   = 4101;
constexpr int IDC_CONV_RADIO_FILE  = 4102;
constexpr int IDC_CONV_SRC_EDIT    = 4103;
constexpr int IDC_CONV_SRC_BROWSE  = 4104;
constexpr int IDC_CONV_FMT_COMBO   = 4105;
constexpr int IDC_CONV_DST_EDIT    = 4106;
constexpr int IDC_CONV_DST_BROWSE  = 4107;
constexpr int IDC_CONV_RUN         = 4108;
constexpr int IDC_CONV_CLOSE       = 4109;

} // namespace oaiof
