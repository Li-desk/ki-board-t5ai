/**
 * @file reset_netcfg.h
 * @brief Triple-reboot reset network configuration.
 */
#ifndef __RESET_NETCFG_H__
#define __RESET_NETCFG_H__

#ifdef __cplusplus
extern "C" {
#endif

int reset_netconfig_check(void);
int reset_netconfig_start(void);

#ifdef __cplusplus
}
#endif

#endif /* __RESET_NETCFG_H__ */
