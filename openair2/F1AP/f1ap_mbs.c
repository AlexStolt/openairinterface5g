/*
 * SPDX-License-Identifier: LicenseRef-CSSL-1.0
 */

/*! \file f1ap_mbs.c
 * \brief Broadcast Context Setup over F1AP (TS 38.473, Rel-17 MBS)
 *
 * How the CU tells the DU that a broadcast session exists. The DU is where
 * SIB20 and the group scheduling live, so until this arrives the DU has no
 * way of knowing about a session the core created -- which is why it used to
 * read one from a file beside the binary.
 *
 * Only the setup procedure is here. Modification and release follow.
 */

#include "f1ap_mbs.h"

#include "f1ap_common.h"
#include "f1ap_encoder.h"
#include "f1ap_lib_common.h"
#include "f1ap_itti_messaging.h"
#include "common/utils/oai_asn1.h"
#include "common/utils/assertions.h"
#include "openair2/LAYER2/NR_MAC_gNB/mac_rrc_dl_handler.h"

#include "F1AP_F1AP-PDU.h"
#include "F1AP_InitiatingMessage.h"
#include "F1AP_BroadcastContextSetupRequest.h"
#include "F1AP_ProtocolIE-Field.h"
#include "F1AP_BroadcastMRBs-ToBeSetup-List.h"
#include "F1AP_BroadcastMRBs-ToBeSetup-Item.h"
#include "F1AP_MBS-Session-ID.h"
#include "F1AP_MBS-CUtoDURRCInformation.h"
#include "F1AP_MBS-Broadcast-Cell-Item.h"
#include "F1AP_MBS-Broadcast-MRB-Item.h"
#include "F1AP_MBS-Flows-Mapped-To-MRB-Item.h"
#include "F1AP_MBSF1UInformation.h"
#include "F1AP_NonDynamic5QIDescriptor.h"
#include "F1AP_GTPTunnel.h"
#include "F1AP_SuccessfulOutcome.h"
#include "F1AP_BroadcastContextSetupResponse.h"
#include "F1AP_BroadcastMRBs-Setup-List.h"
#include "F1AP_BroadcastMRBs-Setup-Item.h"
#include "F1AP_BroadcastContextReleaseCommand.h"
#include "F1AP_BroadcastContextReleaseComplete.h"
#include "F1AP_MulticastContextSetupRequest.h"
#include "F1AP_MulticastContextSetupResponse.h"
#include "F1AP_MulticastMRBs-ToBeSetup-List.h"
#include "F1AP_MulticastMRBs-ToBeSetup-Item.h"
#include "F1AP_MulticastMRBs-Setup-List.h"
#include "F1AP_MulticastMRBs-Setup-Item.h"
#include "F1AP_MulticastDistributionSetupRequest.h"
#include "F1AP_MulticastDistributionSetupResponse.h"
#include "F1AP_MulticastF1UContext-ToBeSetup-List.h"
#include "F1AP_MulticastF1UContext-ToBeSetup-Item.h"
#include "F1AP_MulticastF1UContext-Setup-List.h"
#include "F1AP_MulticastF1UContext-Setup-Item.h"
#include "F1AP_MBSMulticastF1UContextDescriptor.h"
#include "F1AP_MulticastContextReleaseCommand.h"
#include "F1AP_MulticastContextReleaseComplete.h"

/* Minimal QoS for a broadcast flow. Nothing reads it yet -- the DU has no
 * MBS QoS handling and the payload does not travel this path -- but the IE
 * is mandatory, so it has to be a valid one. */
static F1AP_QoSFlowLevelQoSParameters_t mbs_qos_parameters(void)
{
  F1AP_QoSFlowLevelQoSParameters_t qos = {0};
  qos.qoS_Characteristics.present = F1AP_QoS_Characteristics_PR_non_Dynamic_5QI;
  asn1cCalloc(qos.qoS_Characteristics.choice.non_Dynamic_5QI, nd);
  nd->fiveQI = 9;
  qos.nGRANallocationRetentionPriority.priorityLevel = F1AP_PriorityLevel_highest;
  qos.nGRANallocationRetentionPriority.pre_emptionCapability = F1AP_Pre_emptionCapability_shall_not_trigger_pre_emption;
  qos.nGRANallocationRetentionPriority.pre_emptionVulnerability = F1AP_Pre_emptionVulnerability_not_pre_emptable;
  return qos;
}

F1AP_F1AP_PDU_t *encode_f1ap_broadcast_context_setup_request(const f1ap_broadcast_ctx_setup_t *in)
{
  F1AP_F1AP_PDU_t *pdu = calloc_or_fail(1, sizeof(*pdu));
  pdu->present = F1AP_F1AP_PDU_PR_initiatingMessage;
  asn1cCalloc(pdu->choice.initiatingMessage, msg);
  msg->procedureCode = F1AP_ProcedureCode_id_BroadcastContextSetup;
  msg->criticality = F1AP_Criticality_reject;
  msg->value.present = F1AP_InitiatingMessage__value_PR_BroadcastContextSetupRequest;
  F1AP_BroadcastContextSetupRequest_t *out = &msg->value.choice.BroadcastContextSetupRequest;

  /* mandatory: the CU's identifier for this MBS context */
  {
    asn1cSequenceAdd(out->protocolIEs.list, F1AP_BroadcastContextSetupRequestIEs_t, ie);
    ie->id = F1AP_ProtocolIE_ID_id_gNB_CU_MBS_F1AP_ID;
    ie->criticality = F1AP_Criticality_reject;
    ie->value.present = F1AP_BroadcastContextSetupRequestIEs__value_PR_GNB_CU_MBS_F1AP_ID;
    ie->value.choice.GNB_CU_MBS_F1AP_ID = in->gNB_cu_mbs_f1ap_id;
  }

  /* mandatory: which session, as the core named it */
  {
    asn1cSequenceAdd(out->protocolIEs.list, F1AP_BroadcastContextSetupRequestIEs_t, ie);
    ie->id = F1AP_ProtocolIE_ID_id_MBS_Session_ID;
    ie->criticality = F1AP_Criticality_reject;
    ie->value.present = F1AP_BroadcastContextSetupRequestIEs__value_PR_MBS_Session_ID;
    OCTET_STRING_fromBuf(&ie->value.choice.MBS_Session_ID.tMGI, (const char *)in->tmgi, sizeof(in->tmgi));
  }

  /* mandatory: the cells to broadcast on, and the MRB configuration the UE
   * will be told about. One cell, because the DU has one. */
  {
    asn1cSequenceAdd(out->protocolIEs.list, F1AP_BroadcastContextSetupRequestIEs_t, ie);
    ie->id = F1AP_ProtocolIE_ID_id_MBS_CUtoDURRCInformation;
    ie->criticality = F1AP_Criticality_reject;
    ie->value.present = F1AP_BroadcastContextSetupRequestIEs__value_PR_MBS_CUtoDURRCInformation;
    F1AP_MBS_CUtoDURRCInformation_t *rrcinfo = &ie->value.choice.MBS_CUtoDURRCInformation;

    asn1cSequenceAdd(rrcinfo->mBS_Broadcast_Cell_List.list, F1AP_MBS_Broadcast_Cell_Item_t, cell);
    MCC_MNC_TO_PLMNID(in->plmn.mcc, in->plmn.mnc, in->plmn.mnc_digit_length, &cell->nRCGI.pLMN_Identity);
    NR_CELL_ID_TO_BIT_STRING(in->nr_cellid, &cell->nRCGI.nRCellIdentity);

    asn1cSequenceAdd(rrcinfo->mBS_Broadcast_MRB_List.list, F1AP_MBS_Broadcast_MRB_Item_t, mrb);
    mrb->mRB_ID = in->mrb_id;
    /* The PDCP configuration the UE is given for this MRB, as an encoded
     * RRC structure. The DU builds its own from nr_mbs_rlc_params() today,
     * so this is empty rather than wrong -- it becomes the real thing when
     * the CU owns the MRB configuration. */
    OCTET_STRING_fromBuf(&mrb->mRB_PDCP_Config_Broadcast, "", 0);
  }

  /* mandatory: the slice */
  {
    asn1cSequenceAdd(out->protocolIEs.list, F1AP_BroadcastContextSetupRequestIEs_t, ie);
    ie->id = F1AP_ProtocolIE_ID_id_SNSSAI;
    ie->criticality = F1AP_Criticality_reject;
    ie->value.present = F1AP_BroadcastContextSetupRequestIEs__value_PR_SNSSAI;
    const nssai_t nssai = {.sst = in->sst, .sd = 0xffffff};
    ie->value.choice.SNSSAI = encode_nssai(&nssai);
  }

  /* mandatory: the bearers */
  {
    asn1cSequenceAdd(out->protocolIEs.list, F1AP_BroadcastContextSetupRequestIEs_t, ie);
    ie->id = F1AP_ProtocolIE_ID_id_BroadcastMRBs_ToBeSetup_List;
    ie->criticality = F1AP_Criticality_reject;
    ie->value.present = F1AP_BroadcastContextSetupRequestIEs__value_PR_BroadcastMRBs_ToBeSetup_List;

    asn1cSequenceAdd(ie->value.choice.BroadcastMRBs_ToBeSetup_List.list, F1AP_BroadcastMRBs_ToBeSetup_ItemIEs_t, item_ies);
    item_ies->id = F1AP_ProtocolIE_ID_id_BroadcastMRBs_ToBeSetup_Item;
    item_ies->criticality = F1AP_Criticality_reject;
    item_ies->value.present = F1AP_BroadcastMRBs_ToBeSetup_ItemIEs__value_PR_BroadcastMRBs_ToBeSetup_Item;
    F1AP_BroadcastMRBs_ToBeSetup_Item_t *mrb = &item_ies->value.choice.BroadcastMRBs_ToBeSetup_Item;

    mrb->mRB_ID = in->mrb_id;
    mrb->mRB_QoSInformation = mbs_qos_parameters();

    asn1cSequenceAdd(mrb->mBS_Flows_Mapped_To_MRB_List.list, F1AP_MBS_Flows_Mapped_To_MRB_Item_t, flow);
    flow->mBS_QoSFlowIdentifier = 1;
    flow->mbs_QoSFlowLevelQoSParameters = mbs_qos_parameters();

    /* The F1-U tunnel the CU-UP will send this MRB on.
     *
     * There is no such tunnel yet: the broadcast user plane is not
     * implemented, so nothing will ever arrive on it. The IE is mandatory,
     * so it carries the CU's own address and a zero TEID, and it is the one
     * field in this message that is a placeholder rather than a fact. It
     * becomes real when the CU-UP terminates the broadcast tunnel. */
    mrb->bcBearerCtxtF1U_TNLInfoatCU.present = F1AP_BCBearerContextF1U_TNLInfo_PR_locationindpendent;
    asn1cCalloc(mrb->bcBearerCtxtF1U_TNLInfoatCU.choice.locationindpendent, f1u);
    f1u->mbs_f1u_info.present = F1AP_UPTransportLayerInformation_PR_gTPTunnel;
    asn1cCalloc(f1u->mbs_f1u_info.choice.gTPTunnel, gtp);
    TRANSPORT_LAYER_ADDRESS_IPv4_TO_BIT_STRING(0, &gtp->transportLayerAddress);
    INT32_TO_OCTET_STRING(0, &gtp->gTP_TEID);
  }

  return pdu;
}

bool decode_f1ap_broadcast_context_setup_request(f1ap_broadcast_ctx_setup_t *out, const F1AP_F1AP_PDU_t *pdu)
{
  memset(out, 0, sizeof(*out));
  const F1AP_BroadcastContextSetupRequest_t *in = &pdu->choice.initiatingMessage->value.choice.BroadcastContextSetupRequest;
  for (int i = 0; i < in->protocolIEs.list.count; i++) {
    const F1AP_BroadcastContextSetupRequestIEs_t *ie = in->protocolIEs.list.array[i];
    switch (ie->id) {
      case F1AP_ProtocolIE_ID_id_gNB_CU_MBS_F1AP_ID:
        out->gNB_cu_mbs_f1ap_id = ie->value.choice.GNB_CU_MBS_F1AP_ID;
        break;
      case F1AP_ProtocolIE_ID_id_MBS_Session_ID: {
        const OCTET_STRING_t *t = &ie->value.choice.MBS_Session_ID.tMGI;
        if (t->size != (int)sizeof(out->tmgi))
          return false;
        memcpy(out->tmgi, t->buf, sizeof(out->tmgi));
        break;
      }
      case F1AP_ProtocolIE_ID_id_MBS_CUtoDURRCInformation: {
        /* the cell the session is to be broadcast in: the DU looks it up by its NR CGI */
        const F1AP_MBS_CUtoDURRCInformation_t *rrcinfo = &ie->value.choice.MBS_CUtoDURRCInformation;
        if (rrcinfo->mBS_Broadcast_Cell_List.list.count < 1)
          return false;
        const F1AP_MBS_Broadcast_Cell_Item_t *cell = rrcinfo->mBS_Broadcast_Cell_List.list.array[0];
        PLMNID_TO_MCC_MNC(&cell->nRCGI.pLMN_Identity, out->plmn.mcc, out->plmn.mnc, out->plmn.mnc_digit_length);
        BIT_STRING_TO_NR_CELL_IDENTITY(&cell->nRCGI.nRCellIdentity, out->nr_cellid);
        break;
      }
      case F1AP_ProtocolIE_ID_id_BroadcastMRBs_ToBeSetup_List: {
        const F1AP_BroadcastMRBs_ToBeSetup_List_t *l = &ie->value.choice.BroadcastMRBs_ToBeSetup_List;
        if (l->list.count > 0) {
          const F1AP_BroadcastMRBs_ToBeSetup_ItemIEs_t *it =
              (const F1AP_BroadcastMRBs_ToBeSetup_ItemIEs_t *)l->list.array[0];
          out->mrb_id = it->value.choice.BroadcastMRBs_ToBeSetup_Item.mRB_ID;
        }
        break;
      }
      default:
        break;
    }
  }
  return true;
}

void CU_send_BROADCAST_CONTEXT_SETUP_REQUEST(sctp_assoc_t assoc_id, const f1ap_broadcast_ctx_setup_t *req)
{
  F1AP_F1AP_PDU_t *pdu = encode_f1ap_broadcast_context_setup_request(req);
  uint8_t *buffer = NULL;
  uint32_t len = 0;
  if (f1ap_encode_pdu(pdu, &buffer, &len) < 0) {
    LOG_E(F1AP, "MBS: failed to encode Broadcast Context Setup Request\n");
    ASN_STRUCT_FREE(asn_DEF_F1AP_F1AP_PDU, pdu);
    return;
  }
  ASN_STRUCT_FREE(asn_DEF_F1AP_F1AP_PDU, pdu);
  f1ap_itti_send_sctp_data_req(assoc_id, buffer, len);
  LOG_A(F1AP, "MBS: Broadcast Context Setup Request sent to the DU\n");
}

int DU_handle_BROADCAST_CONTEXT_SETUP_REQUEST(instance_t instance,
                                              sctp_assoc_t assoc_id,
                                              uint32_t stream,
                                              F1AP_F1AP_PDU_t *pdu)
{
  f1ap_broadcast_ctx_setup_t req = {0};
  if (!decode_f1ap_broadcast_context_setup_request(&req, pdu)) {
    LOG_E(F1AP, "MBS: failed to decode Broadcast Context Setup Request\n");
    return -1;
  }
  LOG_A(F1AP,
        "MBS: Broadcast Context Setup for TMGI %02x%02x%02x%02x%02x%02x, MRB %ld\n",
        req.tmgi[0], req.tmgi[1], req.tmgi[2], req.tmgi[3], req.tmgi[4], req.tmgi[5],
        req.mrb_id);
  broadcast_context_setup(&req);
  return 0;
}

/* Broadcast Context Setup Response (TS 38.473 §9.2.10.1.2), DU -> CU: the DU's id of the session, and for the MRB the
 * F1-U tunnel at the DU on which the CU sends its PDCP PDUs */
static F1AP_F1AP_PDU_t *encode_f1ap_broadcast_context_setup_response(const f1ap_broadcast_ctx_setup_resp_t *in)
{
  F1AP_F1AP_PDU_t *pdu = calloc_or_fail(1, sizeof(*pdu));
  pdu->present = F1AP_F1AP_PDU_PR_successfulOutcome;
  asn1cCalloc(pdu->choice.successfulOutcome, msg);
  msg->procedureCode = F1AP_ProcedureCode_id_BroadcastContextSetup;
  msg->criticality = F1AP_Criticality_reject;
  msg->value.present = F1AP_SuccessfulOutcome__value_PR_BroadcastContextSetupResponse;
  F1AP_BroadcastContextSetupResponse_t *out = &msg->value.choice.BroadcastContextSetupResponse;

  asn1cSequenceAdd(out->protocolIEs.list, F1AP_BroadcastContextSetupResponseIEs_t, ie1);
  ie1->id = F1AP_ProtocolIE_ID_id_gNB_CU_MBS_F1AP_ID;
  ie1->criticality = F1AP_Criticality_reject;
  ie1->value.present = F1AP_BroadcastContextSetupResponseIEs__value_PR_GNB_CU_MBS_F1AP_ID;
  ie1->value.choice.GNB_CU_MBS_F1AP_ID = in->gNB_cu_mbs_f1ap_id;

  asn1cSequenceAdd(out->protocolIEs.list, F1AP_BroadcastContextSetupResponseIEs_t, ie2);
  ie2->id = F1AP_ProtocolIE_ID_id_gNB_DU_MBS_F1AP_ID;
  ie2->criticality = F1AP_Criticality_reject;
  ie2->value.present = F1AP_BroadcastContextSetupResponseIEs__value_PR_GNB_DU_MBS_F1AP_ID;
  ie2->value.choice.GNB_DU_MBS_F1AP_ID = in->gNB_du_mbs_f1ap_id;

  asn1cSequenceAdd(out->protocolIEs.list, F1AP_BroadcastContextSetupResponseIEs_t, ie3);
  ie3->id = F1AP_ProtocolIE_ID_id_BroadcastMRBs_Setup_List;
  ie3->criticality = F1AP_Criticality_reject;
  ie3->value.present = F1AP_BroadcastContextSetupResponseIEs__value_PR_BroadcastMRBs_Setup_List;
  asn1cSequenceAdd(ie3->value.choice.BroadcastMRBs_Setup_List.list, F1AP_BroadcastMRBs_Setup_ItemIEs_t, item_ies);
  item_ies->id = F1AP_ProtocolIE_ID_id_BroadcastMRBs_Setup_Item;
  item_ies->criticality = F1AP_Criticality_reject;
  item_ies->value.present = F1AP_BroadcastMRBs_Setup_ItemIEs__value_PR_BroadcastMRBs_Setup_Item;
  F1AP_BroadcastMRBs_Setup_Item_t *mrb = &item_ies->value.choice.BroadcastMRBs_Setup_Item;
  mrb->mRB_ID = in->mrb_id;
  mrb->bcBearerCtxtF1U_TNLInfoatDU.present = F1AP_BCBearerContextF1U_TNLInfo_PR_locationindpendent;
  asn1cCalloc(mrb->bcBearerCtxtF1U_TNLInfoatDU.choice.locationindpendent, f1u);
  f1u->mbs_f1u_info.present = F1AP_UPTransportLayerInformation_PR_gTPTunnel;
  asn1cCalloc(f1u->mbs_f1u_info.choice.gTPTunnel, gtp);
  TRANSPORT_LAYER_ADDRESS_IPv4_TO_BIT_STRING(in->du_f1u_addr, &gtp->transportLayerAddress);
  INT32_TO_OCTET_STRING(in->du_f1u_teid, &gtp->gTP_TEID);
  return pdu;
}

static bool decode_f1ap_broadcast_context_setup_response(f1ap_broadcast_ctx_setup_resp_t *out, const F1AP_F1AP_PDU_t *pdu)
{
  memset(out, 0, sizeof(*out));
  bool have_mrb = false;
  const F1AP_BroadcastContextSetupResponse_t *in = &pdu->choice.successfulOutcome->value.choice.BroadcastContextSetupResponse;
  for (int i = 0; i < in->protocolIEs.list.count; i++) {
    const F1AP_BroadcastContextSetupResponseIEs_t *ie = in->protocolIEs.list.array[i];
    switch (ie->id) {
      case F1AP_ProtocolIE_ID_id_gNB_CU_MBS_F1AP_ID:
        out->gNB_cu_mbs_f1ap_id = ie->value.choice.GNB_CU_MBS_F1AP_ID;
        break;
      case F1AP_ProtocolIE_ID_id_gNB_DU_MBS_F1AP_ID:
        out->gNB_du_mbs_f1ap_id = ie->value.choice.GNB_DU_MBS_F1AP_ID;
        break;
      case F1AP_ProtocolIE_ID_id_BroadcastMRBs_Setup_List: {
        const F1AP_BroadcastMRBs_Setup_List_t *l = &ie->value.choice.BroadcastMRBs_Setup_List;
        if (l->list.count < 1)
          break;
        const F1AP_BroadcastMRBs_Setup_ItemIEs_t *it = (const F1AP_BroadcastMRBs_Setup_ItemIEs_t *)l->list.array[0];
        const F1AP_BroadcastMRBs_Setup_Item_t *mrb = &it->value.choice.BroadcastMRBs_Setup_Item;
        if (mrb->bcBearerCtxtF1U_TNLInfoatDU.present != F1AP_BCBearerContextF1U_TNLInfo_PR_locationindpendent)
          return false;
        const F1AP_UPTransportLayerInformation_t *tnl = &mrb->bcBearerCtxtF1U_TNLInfoatDU.choice.locationindpendent->mbs_f1u_info;
        if (tnl->present != F1AP_UPTransportLayerInformation_PR_gTPTunnel)
          return false;
        out->mrb_id = mrb->mRB_ID;
        BIT_STRING_TO_TRANSPORT_LAYER_ADDRESS_IPv4(&tnl->choice.gTPTunnel->transportLayerAddress, out->du_f1u_addr);
        OCTET_STRING_TO_INT32(&tnl->choice.gTPTunnel->gTP_TEID, out->du_f1u_teid);
        have_mrb = true;
        break;
      }
      default:
        break;
    }
  }
  return have_mrb;
}

static void f1ap_send_pdu(sctp_assoc_t assoc_id, F1AP_F1AP_PDU_t *pdu, const char *what)
{
  uint8_t *buffer = NULL;
  uint32_t len = 0;
  const int ret = f1ap_encode_pdu(pdu, &buffer, &len);
  ASN_STRUCT_FREE(asn_DEF_F1AP_F1AP_PDU, pdu);
  if (ret < 0) {
    LOG_E(F1AP, "MBS: failed to encode %s\n", what);
    return;
  }
  f1ap_itti_send_sctp_data_req(assoc_id, buffer, len);
}

void DU_send_BROADCAST_CONTEXT_SETUP_RESPONSE(sctp_assoc_t assoc_id, const f1ap_broadcast_ctx_setup_resp_t *resp)
{
  f1ap_send_pdu(assoc_id, encode_f1ap_broadcast_context_setup_response(resp), "Broadcast Context Setup Response");
  LOG_A(F1AP, "MBS: Broadcast Context Setup Response sent to the CU, MRB %ld on F1-U TEID 0x%x\n", resp->mrb_id, resp->du_f1u_teid);
}

/* the DU's id of each broadcast session, by the CU's: the release names the session by both (TS 38.473 §9.2.10.2) */
#define F1AP_MBS_MAX_BROADCAST 8
static struct {
  uint32_t cu_id;
  uint32_t du_id;
  bool used;
} bc_ids[F1AP_MBS_MAX_BROADCAST];

int CU_handle_BROADCAST_CONTEXT_SETUP_RESPONSE(instance_t instance, sctp_assoc_t assoc_id, uint32_t stream, F1AP_F1AP_PDU_t *pdu)
{
  f1ap_broadcast_ctx_setup_resp_t resp;
  if (!decode_f1ap_broadcast_context_setup_response(&resp, pdu)) {
    LOG_E(F1AP, "MBS: failed to decode Broadcast Context Setup Response\n");
    return -1;
  }
  int i = 0;
  while (i < F1AP_MBS_MAX_BROADCAST && bc_ids[i].used && bc_ids[i].cu_id != resp.gNB_cu_mbs_f1ap_id)
    i++;
  if (i < F1AP_MBS_MAX_BROADCAST)
    bc_ids[i] = (typeof(bc_ids[0])){.cu_id = resp.gNB_cu_mbs_f1ap_id, .du_id = resp.gNB_du_mbs_f1ap_id, .used = true};
  LOG_A(F1AP, "MBS: Broadcast Context Setup Response, MRB %ld on the DU's F1-U TEID 0x%x\n", resp.mrb_id, resp.du_f1u_teid);
  MessageDef *msg = itti_alloc_new_message(TASK_CU_F1, 0, F1AP_BROADCAST_CONTEXT_SETUP_RESP);
  msg->ittiMsgHeader.originInstance = assoc_id;
  F1AP_BROADCAST_CONTEXT_SETUP_RESP(msg) = resp;
  itti_send_msg_to_task(TASK_RRC_GNB, instance, msg);
  return 0;
}

/* Broadcast Context Release Command (TS 38.473 §9.2.10.2.1), CU -> DU */
void CU_send_BROADCAST_CONTEXT_RELEASE_COMMAND(sctp_assoc_t assoc_id, const f1ap_broadcast_ctx_release_t *req)
{
  uint32_t du_id = 0;
  bool found = false;
  for (int i = 0; i < F1AP_MBS_MAX_BROADCAST && !found; i++) {
    if (bc_ids[i].used && bc_ids[i].cu_id == req->gNB_cu_mbs_f1ap_id) {
      du_id = bc_ids[i].du_id;
      bc_ids[i].used = false;
      found = true;
    }
  }
  if (!found) {
    LOG_E(F1AP, "MBS: release of broadcast context %u that the DU never confirmed\n", req->gNB_cu_mbs_f1ap_id);
    return;
  }
  F1AP_F1AP_PDU_t *pdu = calloc_or_fail(1, sizeof(*pdu));
  pdu->present = F1AP_F1AP_PDU_PR_initiatingMessage;
  asn1cCalloc(pdu->choice.initiatingMessage, msg);
  msg->procedureCode = F1AP_ProcedureCode_id_BroadcastContextRelease;
  msg->criticality = F1AP_Criticality_reject;
  msg->value.present = F1AP_InitiatingMessage__value_PR_BroadcastContextReleaseCommand;
  F1AP_BroadcastContextReleaseCommand_t *out = &msg->value.choice.BroadcastContextReleaseCommand;
  asn1cSequenceAdd(out->protocolIEs.list, F1AP_BroadcastContextReleaseCommandIEs_t, ie1);
  ie1->id = F1AP_ProtocolIE_ID_id_gNB_CU_MBS_F1AP_ID;
  ie1->criticality = F1AP_Criticality_reject;
  ie1->value.present = F1AP_BroadcastContextReleaseCommandIEs__value_PR_GNB_CU_MBS_F1AP_ID;
  ie1->value.choice.GNB_CU_MBS_F1AP_ID = req->gNB_cu_mbs_f1ap_id;
  asn1cSequenceAdd(out->protocolIEs.list, F1AP_BroadcastContextReleaseCommandIEs_t, ie2);
  ie2->id = F1AP_ProtocolIE_ID_id_gNB_DU_MBS_F1AP_ID;
  ie2->criticality = F1AP_Criticality_reject;
  ie2->value.present = F1AP_BroadcastContextReleaseCommandIEs__value_PR_GNB_DU_MBS_F1AP_ID;
  ie2->value.choice.GNB_DU_MBS_F1AP_ID = du_id;
  asn1cSequenceAdd(out->protocolIEs.list, F1AP_BroadcastContextReleaseCommandIEs_t, ie3);
  ie3->id = F1AP_ProtocolIE_ID_id_Cause;
  ie3->criticality = F1AP_Criticality_ignore;
  ie3->value.present = F1AP_BroadcastContextReleaseCommandIEs__value_PR_Cause;
  ie3->value.choice.Cause.present = F1AP_Cause_PR_radioNetwork;
  ie3->value.choice.Cause.choice.radioNetwork = F1AP_CauseRadioNetwork_normal_release;
  f1ap_send_pdu(assoc_id, pdu, "Broadcast Context Release Command");
  LOG_A(F1AP, "MBS: Broadcast Context Release Command sent to the DU\n");
}

int DU_handle_BROADCAST_CONTEXT_RELEASE_COMMAND(instance_t instance, sctp_assoc_t assoc_id, uint32_t stream, F1AP_F1AP_PDU_t *pdu)
{
  f1ap_broadcast_ctx_release_t req = {0};
  const F1AP_BroadcastContextReleaseCommand_t *in = &pdu->choice.initiatingMessage->value.choice.BroadcastContextReleaseCommand;
  for (int i = 0; i < in->protocolIEs.list.count; i++) {
    const F1AP_BroadcastContextReleaseCommandIEs_t *ie = in->protocolIEs.list.array[i];
    if (ie->id == F1AP_ProtocolIE_ID_id_gNB_CU_MBS_F1AP_ID)
      req.gNB_cu_mbs_f1ap_id = ie->value.choice.GNB_CU_MBS_F1AP_ID;
    else if (ie->id == F1AP_ProtocolIE_ID_id_gNB_DU_MBS_F1AP_ID)
      req.gNB_du_mbs_f1ap_id = ie->value.choice.GNB_DU_MBS_F1AP_ID;
  }
  LOG_A(F1AP, "MBS: Broadcast Context Release Command for the DU's session %u\n", req.gNB_du_mbs_f1ap_id);
  broadcast_context_release(&req);

  /* Broadcast Context Release Complete (TS 38.473 §9.2.10.2.2) */
  F1AP_F1AP_PDU_t *cpl = calloc_or_fail(1, sizeof(*cpl));
  cpl->present = F1AP_F1AP_PDU_PR_successfulOutcome;
  asn1cCalloc(cpl->choice.successfulOutcome, msg);
  msg->procedureCode = F1AP_ProcedureCode_id_BroadcastContextRelease;
  msg->criticality = F1AP_Criticality_reject;
  msg->value.present = F1AP_SuccessfulOutcome__value_PR_BroadcastContextReleaseComplete;
  F1AP_BroadcastContextReleaseComplete_t *out = &msg->value.choice.BroadcastContextReleaseComplete;
  asn1cSequenceAdd(out->protocolIEs.list, F1AP_BroadcastContextReleaseCompleteIEs_t, ie1);
  ie1->id = F1AP_ProtocolIE_ID_id_gNB_CU_MBS_F1AP_ID;
  ie1->criticality = F1AP_Criticality_reject;
  ie1->value.present = F1AP_BroadcastContextReleaseCompleteIEs__value_PR_GNB_CU_MBS_F1AP_ID;
  ie1->value.choice.GNB_CU_MBS_F1AP_ID = req.gNB_cu_mbs_f1ap_id;
  asn1cSequenceAdd(out->protocolIEs.list, F1AP_BroadcastContextReleaseCompleteIEs_t, ie2);
  ie2->id = F1AP_ProtocolIE_ID_id_gNB_DU_MBS_F1AP_ID;
  ie2->criticality = F1AP_Criticality_reject;
  ie2->value.present = F1AP_BroadcastContextReleaseCompleteIEs__value_PR_GNB_DU_MBS_F1AP_ID;
  ie2->value.choice.GNB_DU_MBS_F1AP_ID = req.gNB_du_mbs_f1ap_id;
  f1ap_send_pdu(assoc_id, cpl, "Broadcast Context Release Complete");
  return 0;
}

int CU_handle_BROADCAST_CONTEXT_RELEASE_COMPLETE(instance_t instance, sctp_assoc_t assoc_id, uint32_t stream, F1AP_F1AP_PDU_t *pdu)
{
  LOG_A(F1AP, "MBS: Broadcast Context Release Complete from the DU\n");
  return 0;
}

/* ---- multicast: Multicast Context Setup (TS 38.473 §8.14.3), Multicast Distribution Setup (§8.14.6), Multicast
 * Context Release (§8.14.4). The gNB-DU MBS F1AP id of a multicast session is its MRB id, the F1-U context reference
 * (MulticastF1UContextReferenceF1/CU) the MRB id too, as one F1-U context per session carries its one MRB. */

static void mbs_ref_to_octets(uint32_t v, OCTET_STRING_t *o)
{
  const uint8_t b[4] = {v >> 24, v >> 16, v >> 8, v};
  OCTET_STRING_fromBuf(o, (const char *)b, 4);
}

void CU_send_MULTICAST_CONTEXT_SETUP_REQUEST(sctp_assoc_t assoc_id, const f1ap_multicast_ctx_setup_t *req)
{
  F1AP_F1AP_PDU_t *pdu = calloc_or_fail(1, sizeof(*pdu));
  pdu->present = F1AP_F1AP_PDU_PR_initiatingMessage;
  asn1cCalloc(pdu->choice.initiatingMessage, msg);
  msg->procedureCode = F1AP_ProcedureCode_id_MulticastContextSetup;
  msg->criticality = F1AP_Criticality_reject;
  msg->value.present = F1AP_InitiatingMessage__value_PR_MulticastContextSetupRequest;
  F1AP_MulticastContextSetupRequest_t *out = &msg->value.choice.MulticastContextSetupRequest;

  asn1cSequenceAdd(out->protocolIEs.list, F1AP_MulticastContextSetupRequestIEs_t, ie1);
  ie1->id = F1AP_ProtocolIE_ID_id_gNB_CU_MBS_F1AP_ID;
  ie1->criticality = F1AP_Criticality_reject;
  ie1->value.present = F1AP_MulticastContextSetupRequestIEs__value_PR_GNB_CU_MBS_F1AP_ID;
  ie1->value.choice.GNB_CU_MBS_F1AP_ID = req->gNB_cu_mbs_f1ap_id;

  asn1cSequenceAdd(out->protocolIEs.list, F1AP_MulticastContextSetupRequestIEs_t, ie2);
  ie2->id = F1AP_ProtocolIE_ID_id_MBS_Session_ID;
  ie2->criticality = F1AP_Criticality_reject;
  ie2->value.present = F1AP_MulticastContextSetupRequestIEs__value_PR_MBS_Session_ID;
  OCTET_STRING_fromBuf(&ie2->value.choice.MBS_Session_ID.tMGI, (const char *)req->tmgi, sizeof(req->tmgi));

  asn1cSequenceAdd(out->protocolIEs.list, F1AP_MulticastContextSetupRequestIEs_t, ie3);
  ie3->id = F1AP_ProtocolIE_ID_id_SNSSAI;
  ie3->criticality = F1AP_Criticality_reject;
  ie3->value.present = F1AP_MulticastContextSetupRequestIEs__value_PR_SNSSAI;
  const nssai_t nssai = {.sst = req->sst, .sd = 0xffffff};
  ie3->value.choice.SNSSAI = encode_nssai(&nssai);

  asn1cSequenceAdd(out->protocolIEs.list, F1AP_MulticastContextSetupRequestIEs_t, ie4);
  ie4->id = F1AP_ProtocolIE_ID_id_MulticastMRBs_ToBeSetup_List;
  ie4->criticality = F1AP_Criticality_reject;
  ie4->value.present = F1AP_MulticastContextSetupRequestIEs__value_PR_MulticastMRBs_ToBeSetup_List;
  asn1cSequenceAdd(ie4->value.choice.MulticastMRBs_ToBeSetup_List.list, F1AP_MulticastMRBs_ToBeSetup_ItemIEs_t, item_ies);
  item_ies->id = F1AP_ProtocolIE_ID_id_MulticastMRBs_ToBeSetup_Item;
  item_ies->criticality = F1AP_Criticality_reject;
  item_ies->value.present = F1AP_MulticastMRBs_ToBeSetup_ItemIEs__value_PR_MulticastMRBs_ToBeSetup_Item;
  F1AP_MulticastMRBs_ToBeSetup_Item_t *mrb = &item_ies->value.choice.MulticastMRBs_ToBeSetup_Item;
  mrb->mRB_ID = req->mrb_id;
  mrb->mRB_QoSInformation = mbs_qos_parameters();
  asn1cSequenceAdd(mrb->mBS_Flows_Mapped_To_MRB_List.list, F1AP_MBS_Flows_Mapped_To_MRB_Item_t, flow);
  flow->mBS_QoSFlowIdentifier = 1;
  flow->mbs_QoSFlowLevelQoSParameters = mbs_qos_parameters();
  mrb->mBS_DL_PDCP_SN_Length = F1AP_PDCPSNLength_twelve_bits;

  f1ap_send_pdu(assoc_id, pdu, "Multicast Context Setup Request");
  LOG_A(F1AP, "MBS: Multicast Context Setup Request sent to the DU, MRB %ld\n", req->mrb_id);
}

static void DU_send_MULTICAST_CONTEXT_SETUP_RESPONSE(sctp_assoc_t assoc_id, uint32_t cu_id, uint32_t du_id, long mrb_id)
{
  F1AP_F1AP_PDU_t *pdu = calloc_or_fail(1, sizeof(*pdu));
  pdu->present = F1AP_F1AP_PDU_PR_successfulOutcome;
  asn1cCalloc(pdu->choice.successfulOutcome, msg);
  msg->procedureCode = F1AP_ProcedureCode_id_MulticastContextSetup;
  msg->criticality = F1AP_Criticality_reject;
  msg->value.present = F1AP_SuccessfulOutcome__value_PR_MulticastContextSetupResponse;
  F1AP_MulticastContextSetupResponse_t *out = &msg->value.choice.MulticastContextSetupResponse;
  asn1cSequenceAdd(out->protocolIEs.list, F1AP_MulticastContextSetupResponseIEs_t, ie1);
  ie1->id = F1AP_ProtocolIE_ID_id_gNB_CU_MBS_F1AP_ID;
  ie1->criticality = F1AP_Criticality_reject;
  ie1->value.present = F1AP_MulticastContextSetupResponseIEs__value_PR_GNB_CU_MBS_F1AP_ID;
  ie1->value.choice.GNB_CU_MBS_F1AP_ID = cu_id;
  asn1cSequenceAdd(out->protocolIEs.list, F1AP_MulticastContextSetupResponseIEs_t, ie2);
  ie2->id = F1AP_ProtocolIE_ID_id_gNB_DU_MBS_F1AP_ID;
  ie2->criticality = F1AP_Criticality_reject;
  ie2->value.present = F1AP_MulticastContextSetupResponseIEs__value_PR_GNB_DU_MBS_F1AP_ID;
  ie2->value.choice.GNB_DU_MBS_F1AP_ID = du_id;
  asn1cSequenceAdd(out->protocolIEs.list, F1AP_MulticastContextSetupResponseIEs_t, ie3);
  ie3->id = F1AP_ProtocolIE_ID_id_MulticastMRBs_Setup_List;
  ie3->criticality = F1AP_Criticality_reject;
  ie3->value.present = F1AP_MulticastContextSetupResponseIEs__value_PR_MulticastMRBs_Setup_List;
  asn1cSequenceAdd(ie3->value.choice.MulticastMRBs_Setup_List.list, F1AP_MulticastMRBs_Setup_ItemIEs_t, item_ies);
  item_ies->id = F1AP_ProtocolIE_ID_id_MulticastMRBs_Setup_Item;
  item_ies->criticality = F1AP_Criticality_reject;
  item_ies->value.present = F1AP_MulticastMRBs_Setup_ItemIEs__value_PR_MulticastMRBs_Setup_Item;
  item_ies->value.choice.MulticastMRBs_Setup_Item.mRB_ID = mrb_id;
  f1ap_send_pdu(assoc_id, pdu, "Multicast Context Setup Response");
}

static void DU_send_MULTICAST_DISTRIBUTION_SETUP_REQUEST(sctp_assoc_t assoc_id, const f1ap_multicast_distribution_setup_t *d)
{
  F1AP_F1AP_PDU_t *pdu = calloc_or_fail(1, sizeof(*pdu));
  pdu->present = F1AP_F1AP_PDU_PR_initiatingMessage;
  asn1cCalloc(pdu->choice.initiatingMessage, msg);
  msg->procedureCode = F1AP_ProcedureCode_id_MulticastDistributionSetup;
  msg->criticality = F1AP_Criticality_reject;
  msg->value.present = F1AP_InitiatingMessage__value_PR_MulticastDistributionSetupRequest;
  F1AP_MulticastDistributionSetupRequest_t *out = &msg->value.choice.MulticastDistributionSetupRequest;
  asn1cSequenceAdd(out->protocolIEs.list, F1AP_MulticastDistributionSetupRequestIEs_t, ie1);
  ie1->id = F1AP_ProtocolIE_ID_id_gNB_CU_MBS_F1AP_ID;
  ie1->criticality = F1AP_Criticality_reject;
  ie1->value.present = F1AP_MulticastDistributionSetupRequestIEs__value_PR_GNB_CU_MBS_F1AP_ID;
  ie1->value.choice.GNB_CU_MBS_F1AP_ID = d->gNB_cu_mbs_f1ap_id;
  asn1cSequenceAdd(out->protocolIEs.list, F1AP_MulticastDistributionSetupRequestIEs_t, ie2);
  ie2->id = F1AP_ProtocolIE_ID_id_gNB_DU_MBS_F1AP_ID;
  ie2->criticality = F1AP_Criticality_reject;
  ie2->value.present = F1AP_MulticastDistributionSetupRequestIEs__value_PR_GNB_DU_MBS_F1AP_ID;
  ie2->value.choice.GNB_DU_MBS_F1AP_ID = d->gNB_du_mbs_f1ap_id;
  asn1cSequenceAdd(out->protocolIEs.list, F1AP_MulticastDistributionSetupRequestIEs_t, ie3);
  ie3->id = F1AP_ProtocolIE_ID_id_MBSMulticastF1UContextDescriptor;
  ie3->criticality = F1AP_Criticality_reject;
  ie3->value.present = F1AP_MulticastDistributionSetupRequestIEs__value_PR_MBSMulticastF1UContextDescriptor;
  mbs_ref_to_octets(d->mrb_id, &ie3->value.choice.MBSMulticastF1UContextDescriptor.multicastF1UContextReferenceF1);
  ie3->value.choice.MBSMulticastF1UContextDescriptor.mc_F1UCtxtusage = F1AP_MBSMulticastF1UContextDescriptor__mc_F1UCtxtusage_ptm;
  asn1cSequenceAdd(out->protocolIEs.list, F1AP_MulticastDistributionSetupRequestIEs_t, ie4);
  ie4->id = F1AP_ProtocolIE_ID_id_MulticastF1UContext_ToBeSetup_List;
  ie4->criticality = F1AP_Criticality_reject;
  ie4->value.present = F1AP_MulticastDistributionSetupRequestIEs__value_PR_MulticastF1UContext_ToBeSetup_List;
  asn1cSequenceAdd(ie4->value.choice.MulticastF1UContext_ToBeSetup_List.list, F1AP_MulticastF1UContext_ToBeSetup_ItemIEs_t, it);
  it->id = F1AP_ProtocolIE_ID_id_MulticastF1UContext_ToBeSetup_Item;
  it->criticality = F1AP_Criticality_reject;
  it->value.present = F1AP_MulticastF1UContext_ToBeSetup_ItemIEs__value_PR_MulticastF1UContext_ToBeSetup_Item;
  F1AP_MulticastF1UContext_ToBeSetup_Item_t *item = &it->value.choice.MulticastF1UContext_ToBeSetup_Item;
  item->mRB_ID = d->mrb_id;
  item->mbs_f1u_info_at_DU.present = F1AP_UPTransportLayerInformation_PR_gTPTunnel;
  asn1cCalloc(item->mbs_f1u_info_at_DU.choice.gTPTunnel, gtp);
  TRANSPORT_LAYER_ADDRESS_IPv4_TO_BIT_STRING(d->du_f1u_addr, &gtp->transportLayerAddress);
  INT32_TO_OCTET_STRING(d->du_f1u_teid, &gtp->gTP_TEID);
  f1ap_send_pdu(assoc_id, pdu, "Multicast Distribution Setup Request");
  LOG_A(F1AP, "MBS: Multicast Distribution Setup Request sent to the CU, MRB %ld on F1-U TEID 0x%x\n", d->mrb_id, d->du_f1u_teid);
}

int DU_handle_MULTICAST_CONTEXT_SETUP_REQUEST(instance_t instance, sctp_assoc_t assoc_id, uint32_t stream, F1AP_F1AP_PDU_t *pdu)
{
  f1ap_multicast_ctx_setup_t req = {0};
  const F1AP_MulticastContextSetupRequest_t *in = &pdu->choice.initiatingMessage->value.choice.MulticastContextSetupRequest;
  bool have_mrb = false, have_tmgi = false;
  for (int i = 0; i < in->protocolIEs.list.count; i++) {
    const F1AP_MulticastContextSetupRequestIEs_t *ie = in->protocolIEs.list.array[i];
    switch (ie->id) {
      case F1AP_ProtocolIE_ID_id_gNB_CU_MBS_F1AP_ID:
        req.gNB_cu_mbs_f1ap_id = ie->value.choice.GNB_CU_MBS_F1AP_ID;
        break;
      case F1AP_ProtocolIE_ID_id_MBS_Session_ID: {
        const OCTET_STRING_t *t = &ie->value.choice.MBS_Session_ID.tMGI;
        have_tmgi = t->size == (int)sizeof(req.tmgi);
        if (have_tmgi)
          memcpy(req.tmgi, t->buf, sizeof(req.tmgi));
        break;
      }
      case F1AP_ProtocolIE_ID_id_MulticastMRBs_ToBeSetup_List: {
        const F1AP_MulticastMRBs_ToBeSetup_List_t *l = &ie->value.choice.MulticastMRBs_ToBeSetup_List;
        if (l->list.count > 0) {
          const F1AP_MulticastMRBs_ToBeSetup_ItemIEs_t *it = (const F1AP_MulticastMRBs_ToBeSetup_ItemIEs_t *)l->list.array[0];
          req.mrb_id = it->value.choice.MulticastMRBs_ToBeSetup_Item.mRB_ID;
          have_mrb = true;
        }
        break;
      }
      default:
        break;
    }
  }
  if (!have_mrb || !have_tmgi) {
    LOG_E(F1AP, "MBS: Multicast Context Setup Request without session or MRB\n");
    return -1;
  }
  LOG_A(F1AP, "MBS: Multicast Context Setup for TMGI %02x%02x%02x%02x%02x%02x, MRB %ld\n",
        req.tmgi[0], req.tmgi[1], req.tmgi[2], req.tmgi[3], req.tmgi[4], req.tmgi[5], req.mrb_id);
  f1ap_multicast_distribution_setup_t dist = {0};
  if (!multicast_context_setup(&req, &dist))
    return -1;
  DU_send_MULTICAST_CONTEXT_SETUP_RESPONSE(assoc_id, req.gNB_cu_mbs_f1ap_id, dist.gNB_du_mbs_f1ap_id, req.mrb_id);
  DU_send_MULTICAST_DISTRIBUTION_SETUP_REQUEST(assoc_id, &dist);
  return 0;
}

int CU_handle_MULTICAST_CONTEXT_SETUP_RESPONSE(instance_t instance, sctp_assoc_t assoc_id, uint32_t stream, F1AP_F1AP_PDU_t *pdu)
{
  LOG_A(F1AP, "MBS: Multicast Context Setup Response from the DU\n");
  return 0;
}

int CU_handle_MULTICAST_DISTRIBUTION_SETUP_REQUEST(instance_t instance, sctp_assoc_t assoc_id, uint32_t stream, F1AP_F1AP_PDU_t *pdu)
{
  f1ap_multicast_distribution_setup_t d = {0};
  bool have = false;
  const F1AP_MulticastDistributionSetupRequest_t *in = &pdu->choice.initiatingMessage->value.choice.MulticastDistributionSetupRequest;
  OCTET_STRING_t ref = {0};
  for (int i = 0; i < in->protocolIEs.list.count; i++) {
    const F1AP_MulticastDistributionSetupRequestIEs_t *ie = in->protocolIEs.list.array[i];
    switch (ie->id) {
      case F1AP_ProtocolIE_ID_id_gNB_CU_MBS_F1AP_ID:
        d.gNB_cu_mbs_f1ap_id = ie->value.choice.GNB_CU_MBS_F1AP_ID;
        break;
      case F1AP_ProtocolIE_ID_id_gNB_DU_MBS_F1AP_ID:
        d.gNB_du_mbs_f1ap_id = ie->value.choice.GNB_DU_MBS_F1AP_ID;
        break;
      case F1AP_ProtocolIE_ID_id_MBSMulticastF1UContextDescriptor:
        ref = ie->value.choice.MBSMulticastF1UContextDescriptor.multicastF1UContextReferenceF1;
        break;
      case F1AP_ProtocolIE_ID_id_MulticastF1UContext_ToBeSetup_List: {
        const F1AP_MulticastF1UContext_ToBeSetup_List_t *l = &ie->value.choice.MulticastF1UContext_ToBeSetup_List;
        if (l->list.count < 1)
          break;
        const F1AP_MulticastF1UContext_ToBeSetup_ItemIEs_t *it = (const F1AP_MulticastF1UContext_ToBeSetup_ItemIEs_t *)l->list.array[0];
        const F1AP_MulticastF1UContext_ToBeSetup_Item_t *item = &it->value.choice.MulticastF1UContext_ToBeSetup_Item;
        if (item->mbs_f1u_info_at_DU.present != F1AP_UPTransportLayerInformation_PR_gTPTunnel)
          break;
        d.mrb_id = item->mRB_ID;
        BIT_STRING_TO_TRANSPORT_LAYER_ADDRESS_IPv4(&item->mbs_f1u_info_at_DU.choice.gTPTunnel->transportLayerAddress, d.du_f1u_addr);
        OCTET_STRING_TO_INT32(&item->mbs_f1u_info_at_DU.choice.gTPTunnel->gTP_TEID, d.du_f1u_teid);
        have = true;
        break;
      }
      default:
        break;
    }
  }
  if (!have) {
    LOG_E(F1AP, "MBS: Multicast Distribution Setup Request without an F1-U tunnel\n");
    return -1;
  }
  LOG_A(F1AP, "MBS: Multicast Distribution Setup Request, MRB %ld on the DU's F1-U TEID 0x%x\n", d.mrb_id, d.du_f1u_teid);

  /* the response: the CU's side of the F1-U context. Nothing is received on it, so its TEID is the reference. */
  F1AP_F1AP_PDU_t *rsp = calloc_or_fail(1, sizeof(*rsp));
  rsp->present = F1AP_F1AP_PDU_PR_successfulOutcome;
  asn1cCalloc(rsp->choice.successfulOutcome, msg);
  msg->procedureCode = F1AP_ProcedureCode_id_MulticastDistributionSetup;
  msg->criticality = F1AP_Criticality_reject;
  msg->value.present = F1AP_SuccessfulOutcome__value_PR_MulticastDistributionSetupResponse;
  F1AP_MulticastDistributionSetupResponse_t *out = &msg->value.choice.MulticastDistributionSetupResponse;
  asn1cSequenceAdd(out->protocolIEs.list, F1AP_MulticastDistributionSetupResponseIEs_t, ie1);
  ie1->id = F1AP_ProtocolIE_ID_id_gNB_CU_MBS_F1AP_ID;
  ie1->criticality = F1AP_Criticality_reject;
  ie1->value.present = F1AP_MulticastDistributionSetupResponseIEs__value_PR_GNB_CU_MBS_F1AP_ID;
  ie1->value.choice.GNB_CU_MBS_F1AP_ID = d.gNB_cu_mbs_f1ap_id;
  asn1cSequenceAdd(out->protocolIEs.list, F1AP_MulticastDistributionSetupResponseIEs_t, ie2);
  ie2->id = F1AP_ProtocolIE_ID_id_gNB_DU_MBS_F1AP_ID;
  ie2->criticality = F1AP_Criticality_reject;
  ie2->value.present = F1AP_MulticastDistributionSetupResponseIEs__value_PR_GNB_DU_MBS_F1AP_ID;
  ie2->value.choice.GNB_DU_MBS_F1AP_ID = d.gNB_du_mbs_f1ap_id;
  asn1cSequenceAdd(out->protocolIEs.list, F1AP_MulticastDistributionSetupResponseIEs_t, ie3);
  ie3->id = F1AP_ProtocolIE_ID_id_MBSMulticastF1UContextDescriptor;
  ie3->criticality = F1AP_Criticality_reject;
  ie3->value.present = F1AP_MulticastDistributionSetupResponseIEs__value_PR_MBSMulticastF1UContextDescriptor;
  if (ref.size == 4)
    OCTET_STRING_fromBuf(&ie3->value.choice.MBSMulticastF1UContextDescriptor.multicastF1UContextReferenceF1, (const char *)ref.buf, 4);
  else
    mbs_ref_to_octets(d.mrb_id, &ie3->value.choice.MBSMulticastF1UContextDescriptor.multicastF1UContextReferenceF1);
  ie3->value.choice.MBSMulticastF1UContextDescriptor.mc_F1UCtxtusage = F1AP_MBSMulticastF1UContextDescriptor__mc_F1UCtxtusage_ptm;
  asn1cSequenceAdd(out->protocolIEs.list, F1AP_MulticastDistributionSetupResponseIEs_t, ie4);
  ie4->id = F1AP_ProtocolIE_ID_id_MulticastF1UContext_Setup_List;
  ie4->criticality = F1AP_Criticality_reject;
  ie4->value.present = F1AP_MulticastDistributionSetupResponseIEs__value_PR_MulticastF1UContext_Setup_List;
  asn1cSequenceAdd(ie4->value.choice.MulticastF1UContext_Setup_List.list, F1AP_MulticastF1UContext_Setup_ItemIEs_t, it);
  it->id = F1AP_ProtocolIE_ID_id_MulticastF1UContext_Setup_Item;
  it->criticality = F1AP_Criticality_reject;
  it->value.present = F1AP_MulticastF1UContext_Setup_ItemIEs__value_PR_MulticastF1UContext_Setup_Item;
  F1AP_MulticastF1UContext_Setup_Item_t *item = &it->value.choice.MulticastF1UContext_Setup_Item;
  item->mRB_ID = d.mrb_id;
  item->mbs_f1u_info_at_CU.present = F1AP_UPTransportLayerInformation_PR_gTPTunnel;
  asn1cCalloc(item->mbs_f1u_info_at_CU.choice.gTPTunnel, gtp);
  in_addr_t cu_addr = 0;
  const f1ap_cudu_inst_t *inst = getCxt(0);
  if (inst && inst->net_config.CU_f1_ip_address)
    inet_pton(AF_INET, inst->net_config.CU_f1_ip_address, &cu_addr);
  TRANSPORT_LAYER_ADDRESS_IPv4_TO_BIT_STRING(cu_addr, &gtp->transportLayerAddress);
  INT32_TO_OCTET_STRING(d.mrb_id, &gtp->gTP_TEID);
  asn1cSequenceAdd(out->protocolIEs.list, F1AP_MulticastDistributionSetupResponseIEs_t, ie5);
  ie5->id = F1AP_ProtocolIE_ID_id_MulticastF1UContextReferenceCU;
  ie5->criticality = F1AP_Criticality_reject;
  ie5->value.present = F1AP_MulticastDistributionSetupResponseIEs__value_PR_MulticastF1UContextReferenceCU;
  mbs_ref_to_octets(d.mrb_id, &ie5->value.choice.MulticastF1UContextReferenceCU);
  f1ap_send_pdu(assoc_id, rsp, "Multicast Distribution Setup Response");

  MessageDef *m = itti_alloc_new_message(TASK_CU_F1, 0, F1AP_MULTICAST_DISTRIBUTION_SETUP_REQ);
  m->ittiMsgHeader.originInstance = assoc_id;
  F1AP_MULTICAST_DISTRIBUTION_SETUP_REQ(m) = d;
  itti_send_msg_to_task(TASK_RRC_GNB, instance, m);
  return 0;
}

int DU_handle_MULTICAST_DISTRIBUTION_SETUP_RESPONSE(instance_t instance, sctp_assoc_t assoc_id, uint32_t stream, F1AP_F1AP_PDU_t *pdu)
{
  LOG_A(F1AP, "MBS: Multicast Distribution Setup Response from the CU\n");
  return 0;
}

void CU_send_MULTICAST_CONTEXT_RELEASE_COMMAND(sctp_assoc_t assoc_id, const f1ap_multicast_ctx_release_t *req)
{
  F1AP_F1AP_PDU_t *pdu = calloc_or_fail(1, sizeof(*pdu));
  pdu->present = F1AP_F1AP_PDU_PR_initiatingMessage;
  asn1cCalloc(pdu->choice.initiatingMessage, msg);
  msg->procedureCode = F1AP_ProcedureCode_id_MulticastContextRelease;
  msg->criticality = F1AP_Criticality_reject;
  msg->value.present = F1AP_InitiatingMessage__value_PR_MulticastContextReleaseCommand;
  F1AP_MulticastContextReleaseCommand_t *out = &msg->value.choice.MulticastContextReleaseCommand;
  asn1cSequenceAdd(out->protocolIEs.list, F1AP_MulticastContextReleaseCommandIEs_t, ie1);
  ie1->id = F1AP_ProtocolIE_ID_id_gNB_CU_MBS_F1AP_ID;
  ie1->criticality = F1AP_Criticality_reject;
  ie1->value.present = F1AP_MulticastContextReleaseCommandIEs__value_PR_GNB_CU_MBS_F1AP_ID;
  ie1->value.choice.GNB_CU_MBS_F1AP_ID = req->gNB_cu_mbs_f1ap_id;
  asn1cSequenceAdd(out->protocolIEs.list, F1AP_MulticastContextReleaseCommandIEs_t, ie2);
  ie2->id = F1AP_ProtocolIE_ID_id_gNB_DU_MBS_F1AP_ID;
  ie2->criticality = F1AP_Criticality_reject;
  ie2->value.present = F1AP_MulticastContextReleaseCommandIEs__value_PR_GNB_DU_MBS_F1AP_ID;
  ie2->value.choice.GNB_DU_MBS_F1AP_ID = req->gNB_du_mbs_f1ap_id;
  asn1cSequenceAdd(out->protocolIEs.list, F1AP_MulticastContextReleaseCommandIEs_t, ie3);
  ie3->id = F1AP_ProtocolIE_ID_id_Cause;
  ie3->criticality = F1AP_Criticality_ignore;
  ie3->value.present = F1AP_MulticastContextReleaseCommandIEs__value_PR_Cause;
  ie3->value.choice.Cause.present = F1AP_Cause_PR_radioNetwork;
  ie3->value.choice.Cause.choice.radioNetwork = F1AP_CauseRadioNetwork_normal_release;
  f1ap_send_pdu(assoc_id, pdu, "Multicast Context Release Command");
  LOG_A(F1AP, "MBS: Multicast Context Release Command sent to the DU\n");
}

int DU_handle_MULTICAST_CONTEXT_RELEASE_COMMAND(instance_t instance, sctp_assoc_t assoc_id, uint32_t stream, F1AP_F1AP_PDU_t *pdu)
{
  f1ap_multicast_ctx_release_t req = {0};
  const F1AP_MulticastContextReleaseCommand_t *in = &pdu->choice.initiatingMessage->value.choice.MulticastContextReleaseCommand;
  for (int i = 0; i < in->protocolIEs.list.count; i++) {
    const F1AP_MulticastContextReleaseCommandIEs_t *ie = in->protocolIEs.list.array[i];
    if (ie->id == F1AP_ProtocolIE_ID_id_gNB_CU_MBS_F1AP_ID)
      req.gNB_cu_mbs_f1ap_id = ie->value.choice.GNB_CU_MBS_F1AP_ID;
    else if (ie->id == F1AP_ProtocolIE_ID_id_gNB_DU_MBS_F1AP_ID)
      req.gNB_du_mbs_f1ap_id = ie->value.choice.GNB_DU_MBS_F1AP_ID;
  }
  multicast_context_release(&req);
  F1AP_F1AP_PDU_t *cpl = calloc_or_fail(1, sizeof(*cpl));
  cpl->present = F1AP_F1AP_PDU_PR_successfulOutcome;
  asn1cCalloc(cpl->choice.successfulOutcome, msg);
  msg->procedureCode = F1AP_ProcedureCode_id_MulticastContextRelease;
  msg->criticality = F1AP_Criticality_reject;
  msg->value.present = F1AP_SuccessfulOutcome__value_PR_MulticastContextReleaseComplete;
  F1AP_MulticastContextReleaseComplete_t *out = &msg->value.choice.MulticastContextReleaseComplete;
  asn1cSequenceAdd(out->protocolIEs.list, F1AP_MulticastContextReleaseCompleteIEs_t, ie1);
  ie1->id = F1AP_ProtocolIE_ID_id_gNB_CU_MBS_F1AP_ID;
  ie1->criticality = F1AP_Criticality_reject;
  ie1->value.present = F1AP_MulticastContextReleaseCompleteIEs__value_PR_GNB_CU_MBS_F1AP_ID;
  ie1->value.choice.GNB_CU_MBS_F1AP_ID = req.gNB_cu_mbs_f1ap_id;
  asn1cSequenceAdd(out->protocolIEs.list, F1AP_MulticastContextReleaseCompleteIEs_t, ie2);
  ie2->id = F1AP_ProtocolIE_ID_id_gNB_DU_MBS_F1AP_ID;
  ie2->criticality = F1AP_Criticality_reject;
  ie2->value.present = F1AP_MulticastContextReleaseCompleteIEs__value_PR_GNB_DU_MBS_F1AP_ID;
  ie2->value.choice.GNB_DU_MBS_F1AP_ID = req.gNB_du_mbs_f1ap_id;
  f1ap_send_pdu(assoc_id, cpl, "Multicast Context Release Complete");
  return 0;
}

int CU_handle_MULTICAST_CONTEXT_RELEASE_COMPLETE(instance_t instance, sctp_assoc_t assoc_id, uint32_t stream, F1AP_F1AP_PDU_t *pdu)
{
  LOG_A(F1AP, "MBS: Multicast Context Release Complete from the DU\n");
  return 0;
}
