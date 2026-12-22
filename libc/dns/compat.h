#pragma once

#include <arpa/inet.h>
#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <features.h>
#include <limits.h>
#include <math.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/cdefs.h>
#include <sys/param.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <bsd/string.h>

// The headers of the host must not see this macro, because it makes errno a plain variable in them.
#define _LIBC 1
#define __BIONIC__ 1
#define ANDROID_CHANGES 1
#define __LIBC_HIDDEN__ __attribute__((visibility("hidden")))
#define __INTRODUCED_IN(level)
#define __INTRODUCED_IN_64(level)
#ifndef __cplusplus
#define __RCSID(text) _Static_assert(1, "")
#endif
#define _DIAGASSERT(e)
#define UNUSED(x) ((void)(x))
#define __UNCONST(a) ((void *)(uintptr_t)(const void *)(a))
#ifndef __unused
#define __unused __attribute__((unused))
#endif

/* The prefix keeps the functions of the host, which have the same names and other structures. */
#define __dn_comp bionic___dn_comp
#define __dn_count_labels bionic___dn_count_labels
#define dn_expand bionic_dn_expand
#define __dn_skipname bionic___dn_skipname
#define __fp_nquery bionic___fp_nquery
#define __fp_query bionic___fp_query
#define __fp_resstat bionic___fp_resstat
#define _getlong bionic__getlong
#define _getshort bionic__getshort
#define __hostalias bionic___hostalias
#define __loc_aton bionic___loc_aton
#define __loc_ntoa bionic___loc_ntoa
#define nsdispatch bionic_nsdispatch
#define _ns_flagdata bionic__ns_flagdata
#define __p_cdname bionic___p_cdname
#define __p_cdnname bionic___p_cdnname
#define __p_cert_syms bionic___p_cert_syms
#define __p_class bionic___p_class
#define __p_class_syms bionic___p_class_syms
#define __p_fqname bionic___p_fqname
#define __p_fqnname bionic___p_fqnname
#define __p_key_syms bionic___p_key_syms
#define __p_option bionic___p_option
#define __p_query bionic___p_query
#define __p_rcode bionic___p_rcode
#define __p_rcode_syms bionic___p_rcode_syms
#define __p_secstodate bionic___p_secstodate
#define __p_section bionic___p_section
#define __p_sockun bionic___p_sockun
#define __p_time bionic___p_time
#define __p_type bionic___p_type
#define __p_type_syms bionic___p_type_syms
#define __putlong bionic___putlong
#define __putshort bionic___putshort
#define __res_close bionic___res_close
#define __res_dnok bionic___res_dnok
#define __res_get_nibblesuffix bionic___res_get_nibblesuffix
#define __res_get_nibblesuffix2 bionic___res_get_nibblesuffix2
#define __res_getservers bionic___res_getservers
#define __res_get_state bionic___res_get_state
#define __res_get_static bionic___res_get_static
#define __res_put_state bionic___res_put_state
#define __res_hnok bionic___res_hnok
#define __res_hostalias bionic___res_hostalias
#define res_init bionic_res_init
#define __res_isourserver bionic___res_isourserver
#define __res_mailok bionic___res_mailok
#define res_mkquery bionic_res_mkquery
#define __res_nameinquery bionic___res_nameinquery
#define __res_nametoclass bionic___res_nametoclass
#define __res_nametotype bionic___res_nametotype
#define __res_nclose bionic___res_nclose
#define __res_ndestroy bionic___res_ndestroy
#define __res_ninit bionic___res_ninit
#define __res_nmkquery bionic___res_nmkquery
#define __res_nopt bionic___res_nopt
#define __res_nquery bionic___res_nquery
#define __res_nquerydomain bionic___res_nquerydomain
#define __res_nsearch bionic___res_nsearch
#define __res_nsend bionic___res_nsend
#define _res_opcodes bionic__res_opcodes
#define __res_opt bionic___res_opt
#define __res_ourserver_p bionic___res_ourserver_p
#define __res_ownok bionic___res_ownok
#define __res_pquery bionic___res_pquery
#define __res_queriesmatch bionic___res_queriesmatch
#define res_query bionic_res_query
#define __res_querydomain bionic___res_querydomain
#define __res_randomid bionic___res_randomid
#define res_search bionic_res_search
#define __res_send bionic___res_send
#define __res_send_setqhook bionic___res_send_setqhook
#define __res_send_setrhook bionic___res_send_setrhook
#define res_setnetcontext bionic_res_setnetcontext
#define __res_setservers bionic___res_setservers
#define _res_stats_calculate_rtt bionic__res_stats_calculate_rtt
#define _res_stats_clear_samples bionic__res_stats_clear_samples
#define _res_stats_set_sample bionic__res_stats_set_sample
#define _res_stats_usable_server bionic__res_stats_usable_server
#define __res_vinit bionic___res_vinit
#define __sym_ntop bionic___sym_ntop
#define __sym_ntos bionic___sym_ntos
#define __sym_ston bionic___sym_ston
#define android_net_res_stats_aggregate bionic_android_net_res_stats_aggregate
#define android_net_res_stats_get_usable_servers bionic_android_net_res_stats_get_usable_servers
#define android_net_res_stats_get_info_for_net bionic_android_net_res_stats_get_info_for_net
#define _resolv_cache_add bionic__resolv_cache_add
#define _resolv_cache_add_resolver_stats_sample bionic__resolv_cache_add_resolver_stats_sample
#define _resolv_cache_get_resolver_stats bionic__resolv_cache_get_resolver_stats
#define _resolv_cache_lookup bionic__resolv_cache_lookup
#define _resolv_cache_query_failed bionic__resolv_cache_query_failed
#define _resolv_populate_res_for_net bionic__resolv_populate_res_for_net
#define _resolv_set_nameservers_for_net bionic__resolv_set_nameservers_for_net
#define _resolv_flush_cache_for_net bionic__resolv_flush_cache_for_net
#define _resolv_delete_cache_for_net bionic__resolv_delete_cache_for_net
#define _resolv_set_default_params bionic__resolv_set_default_params
#define __b64_ntop bionic___b64_ntop
#define __b64_pton bionic___b64_pton
#define __evAddTime bionic___evAddTime
#define __evCmpTime bionic___evCmpTime
#define __evConsIovec bionic___evConsIovec
#define __evConsTime bionic___evConsTime
#define __evNowTime bionic___evNowTime
#define __evSubTime bionic___evSubTime
#define __evTimeSpec bionic___evTimeSpec
#define __evTimeVal bionic___evTimeVal
#define __evUTCTime bionic___evUTCTime
#define __get_h_errno bionic_android_res_h_errno
#ifdef __LP64__
#define ns_format_ttl bionic_ns_format_ttl
#define ns_get16 bionic_ns_get16
#define ns_get32 bionic_ns_get32
#define ns_initparse bionic_ns_initparse
#define ns_msg_getflag bionic_ns_msg_getflag
#define ns_name_compress bionic_ns_name_compress
#define ns_name_eq bionic_ns_name_eq
#define ns_name_labels bionic_ns_name_labels
#define ns_name_length bionic_ns_name_length
#define ns_name_map bionic_ns_name_map
#define ns_name_ntol bionic_ns_name_ntol
#define ns_name_ntop bionic_ns_name_ntop
#define ns_name_owned bionic_ns_name_owned
#define ns_name_pack bionic_ns_name_pack
#define ns_name_pton bionic_ns_name_pton
#define ns_name_pton2 bionic_ns_name_pton2
#define ns_name_rollback bionic_ns_name_rollback
#define ns_name_skip bionic_ns_name_skip
#define ns_name_uncompress bionic_ns_name_uncompress
#define ns_name_unpack bionic_ns_name_unpack
#define ns_name_unpack2 bionic_ns_name_unpack2
#define ns_parserr bionic_ns_parserr
#define ns_parserr2 bionic_ns_parserr2
#define ns_parse_ttl bionic_ns_parse_ttl
#define ns_put16 bionic_ns_put16
#define ns_put32 bionic_ns_put32
#define ns_skiprr bionic_ns_skiprr
#define ns_sprintrr bionic_ns_sprintrr
#define ns_sprintrrf bionic_ns_sprintrrf
#define ns_makecanon bionic_ns_makecanon
#define ns_samename bionic_ns_samename
#define ns_samedomain bionic_ns_samedomain
#define ns_subdomain bionic_ns_subdomain
#define ns_datetosecs bionic_ns_datetosecs
#else
#define __ns_format_ttl bionic___ns_format_ttl
#define __ns_get16 bionic___ns_get16
#define __ns_get32 bionic___ns_get32
#define __ns_initparse bionic___ns_initparse
#define __ns_msg_getflag bionic___ns_msg_getflag
#define __ns_name_compress bionic___ns_name_compress
#define __ns_name_eq bionic___ns_name_eq
#define __ns_name_labels bionic___ns_name_labels
#define __ns_name_length bionic___ns_name_length
#define __ns_name_map bionic___ns_name_map
#define __ns_name_ntol bionic___ns_name_ntol
#define __ns_name_ntop bionic___ns_name_ntop
#define __ns_name_owned bionic___ns_name_owned
#define __ns_name_pack bionic___ns_name_pack
#define __ns_name_pton bionic___ns_name_pton
#define __ns_name_pton2 bionic___ns_name_pton2
#define __ns_name_rollback bionic___ns_name_rollback
#define __ns_name_skip bionic___ns_name_skip
#define __ns_name_uncompress bionic___ns_name_uncompress
#define __ns_name_unpack bionic___ns_name_unpack
#define __ns_name_unpack2 bionic___ns_name_unpack2
#define __ns_parserr bionic___ns_parserr
#define __ns_parserr2 bionic___ns_parserr2
#define __ns_parse_ttl bionic___ns_parse_ttl
#define __ns_put16 bionic___ns_put16
#define __ns_put32 bionic___ns_put32
#define __ns_skiprr bionic___ns_skiprr
#define __ns_sprintrr bionic___ns_sprintrr
#define __ns_sprintrrf bionic___ns_sprintrrf
#define __ns_makecanon bionic___ns_makecanon
#define __ns_samename bionic___ns_samename
#define __ns_samedomain bionic___ns_samedomain
#define __ns_subdomain bionic___ns_subdomain
#define __ns_datetosecs bionic___ns_datetosecs
#endif
