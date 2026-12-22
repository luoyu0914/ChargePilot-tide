#ifndef CP_HISTORY_H
#define CP_HISTORY_H
#include <stddef.h>

#define CP_HISTORY_COLUMNS 22
#define CP_HISTORY_V21 "ts,temp_c,pred_c,wall_c,current_ma,target_ma,soc,state,src,power_mw,voltage_mv,pred_signal,thermal_step_ma,control,screen,scene,shadow_state,shadow_ma,net_w,lead_c,external_hint"
#define CP_HISTORY_HEADER CP_HISTORY_V21 ",cpu_temp_c\n"
int history_append(const char *runtime, const char *row, size_t len);
int history_export(const char *moddir);
int history_command(const char *moddir, const char *query);
#endif
