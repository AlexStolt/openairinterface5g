/*
 * SPDX-License-Identifier: LicenseRef-CSSL-1.0
 */

/* Receiving PDCP entity of an MRB at the UE: it tunes in at whatever COUNT the session is at (TS 38.323 §7.1). */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "LAYER2/nr_pdcp/nr_pdcp_entity.h"
#include "common/utils/assertions.h"
#include "common/utils/LOG/log.h"

#define SN_SIZE 12
#define T_REORDERING_MS 100
#define PAYLOAD 4

typedef struct {
  int delivered;
  uint32_t last;
  bool in_order;
} sink_t;

static void deliver_sdu(void *data, nr_pdcp_entity_t *entity, char *buf, int size, const nr_pdcp_integrity_data_t *msg_integrity)
{
  (void)entity;
  (void)msg_integrity;
  sink_t *sink = data;
  AssertFatal(size == PAYLOAD, "SDU of %d bytes\n", size);
  uint32_t seq;
  memcpy(&seq, buf, sizeof(seq));
  if (sink->delivered > 0 && seq <= sink->last)
    sink->in_order = false;
  sink->last = seq;
  sink->delivered++;
}

/* the UE side of an MRB, as nr_pdcp_add_mrb() creates it */
static nr_pdcp_entity_t *new_mrb(sink_t *sink)
{
  const nr_pdcp_entity_security_keys_and_algos_t no_security = {0};
  nr_pdcp_entity_t *e = new_nr_pdcp_entity(NR_PDCP_DRB_UM, false, 1, 0, false, false, deliver_sdu, sink, NULL, NULL, SN_SIZE,
                                           T_REORDERING_MS, -1, &no_security);
  e->rx_init_on_first_pdu = true;
  return e;
}

/* PDU with sequence number seq of the session (its COUNT at the gNB), the payload carrying seq to check the order */
static void recv(nr_pdcp_entity_t *e, uint32_t seq)
{
  char pdu[2 + PAYLOAD];
  const int sn = seq & ((1 << SN_SIZE) - 1);
  pdu[0] = 0x80 | (sn >> 8);
  pdu[1] = sn & 0xff;
  memcpy(pdu + 2, &seq, sizeof(seq));
  e->recv_pdu(e, pdu, sizeof(pdu));
}

/* receives the PDUs from..to-1 of the session, one per ms, skipping the ones in [gap_from, gap_to), then lets
 * t-Reordering expire */
static void stream(nr_pdcp_entity_t *e, uint64_t *now, uint32_t from, uint32_t to, uint32_t gap_from, uint32_t gap_to)
{
  for (uint32_t seq = from; seq < to; seq++) {
    e->set_time(e, ++*now);
    if (seq < gap_from || seq >= gap_to)
      recv(e, seq);
  }
  for (int i = 0; i <= T_REORDERING_MS + 1; i++)
    e->set_time(e, ++*now);
}

static int check(const char *name, const sink_t *sink, int expected)
{
  const bool ok = sink->delivered == expected && sink->in_order;
  printf("%s: %s (%d of %d SDUs delivered%s)\n", name, ok ? "ok" : "FAILED", sink->delivered, expected,
         sink->in_order ? "" : ", out of order");
  return ok ? 0 : 1;
}

/* tunes in at a given SN and receives across several wraps of the 12-bit SN */
static int tune_in(const char *name, uint32_t first)
{
  sink_t sink = {.in_order = true};
  uint64_t now = 1000;
  nr_pdcp_entity_t *e = new_mrb(&sink);
  stream(e, &now, first, first + 5 * 4096, 0, 0);
  e->delete_entity(e);
  return check(name, &sink, 5 * 4096);
}

/* a reception gap shorter than half the SN space: what is received afterwards is delivered */
static int gap(const char *name, uint32_t first, uint32_t gap_from, uint32_t gap_len)
{
  sink_t sink = {.in_order = true};
  uint64_t now = 1000;
  nr_pdcp_entity_t *e = new_mrb(&sink);
  stream(e, &now, first, first + 3 * 4096, gap_from, gap_from + gap_len);
  e->delete_entity(e);
  return check(name, &sink, 3 * 4096 - gap_len);
}

/* after a re-establishment (handover), the target gNB counts from its own state */
static int reestablishment(void)
{
  const nr_pdcp_entity_security_keys_and_algos_t no_security = {0};
  sink_t sink = {.in_order = true};
  uint64_t now = 1000;
  nr_pdcp_entity_t *e = new_mrb(&sink);
  stream(e, &now, 100, 1100, 0, 0);
  e->reestablish_entity(e, &no_security);
  e->rx_init_on_first_pdu = true;
  sink.delivered = 0;
  sink.last = 0;
  stream(e, &now, 70000, 70000 + 2 * 4096, 0, 0);
  e->delete_entity(e);
  return check("re-establishment", &sink, 2 * 4096);
}

int main(void)
{
  logInit();
  int failed = 0;
  failed += tune_in("tune in at SN 0", 0);
  failed += tune_in("tune in at SN 100", 100);
  failed += tune_in("tune in at SN 2047", 2047);
  failed += tune_in("tune in at SN 2048", 2048);
  failed += tune_in("tune in at SN 3000", 3000);
  failed += tune_in("tune in at SN 4095", 4095);
  failed += gap("gap of 1500 PDUs", 3000, 5000, 1500);
  failed += gap("gap at the SN wrap after tuning in at SN 3000", 3000, 4090, 110);
  failed += gap("gap at the SN wrap after tuning in at SN 100", 100, 4090, 110);
  failed += reestablishment();
  return failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
