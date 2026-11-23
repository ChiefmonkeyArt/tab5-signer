#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <unistd.h>

#include "agent.h"
#include "base64.h"
#include "ice.h"
#include "ports.h"
#include "socket.h"
#include "stun.h"
#include "utils.h"

#define AGENT_POLL_TIMEOUT 1
// T5: checks are timed, not counted in loop passes (which ran out early
// when packets were arriving): resend every 150 ms, give a pair 2.5 s.
#define AGENT_CHECK_RESEND_MS 150
#define AGENT_PAIR_TIMEOUT_MS 2500
#define AGENT_TURN_REFRESH_MS 240000
#define AGENT_REMOTE_CRED_MAX 64
#define AGENT_STUN_RECV_MAXTIMES 1000

void agent_clear_candidates(Agent* agent) {
  agent->local_candidates_count = 0;
  agent->remote_candidates_count = 0;
  agent->candidate_pairs_num = 0;
}

int agent_create(Agent* agent) {
  int ret;
  if ((ret = udp_socket_open(&agent->udp_sockets[0], AF_INET, 0)) < 0) {
    LOGE("Failed to create UDP socket.");
    return ret;
  }
  LOGI("create IPv4 UDP socket: %d", agent->udp_sockets[0].fd);

#if CONFIG_IPV6
  if ((ret = udp_socket_open(&agent->udp_sockets[1], AF_INET6, 0)) < 0) {
    LOGE("Failed to create IPv6 UDP socket.");
    return ret;
  }
  LOGI("create IPv6 UDP socket: %d", agent->udp_sockets[1].fd);
#endif

  agent_clear_candidates(agent);
  memset(agent->remote_ufrag, 0, sizeof(agent->remote_ufrag));
  memset(agent->remote_upwd, 0, sizeof(agent->remote_upwd));
  return 0;
}

static void agent_turn_release(Agent* agent);

void agent_destroy(Agent* agent) {
  agent_turn_release(agent);  // T5: free the relay on the server now, not in 10 minutes
  if (agent->udp_sockets[0].fd > 0) {
    udp_socket_close(&agent->udp_sockets[0]);
  }

#if CONFIG_IPV6
  if (agent->udp_sockets[1].fd > 0) {
    udp_socket_close(&agent->udp_sockets[1]);
  }
#endif
}

static int agent_socket_recv(Agent* agent, Address* addr, uint8_t* buf, int len) {
  int ret = -1;
  int i = 0;
  int maxfd = -1;
  fd_set rfds;
  struct timeval tv;
  int addr_type[] = {
    AF_INET,
#if CONFIG_IPV6
    AF_INET6,
#endif
  };

  tv.tv_sec = 0;
  tv.tv_usec = AGENT_POLL_TIMEOUT * 1000;
  FD_ZERO(&rfds);

  for (i = 0; i < sizeof(addr_type) / sizeof(addr_type[0]); i++) {
    if (agent->udp_sockets[i].fd > maxfd) {
      maxfd = agent->udp_sockets[i].fd;
    }
    if (agent->udp_sockets[i].fd >= 0) {
      FD_SET(agent->udp_sockets[i].fd, &rfds);
    }
  }

  ret = select(maxfd + 1, &rfds, NULL, NULL, &tv);
  if (ret < 0) {
    LOGE("select error");
  } else if (ret == 0) {
    // timeout
  } else {
    for (i = 0; i < 2; i++) {
      if (FD_ISSET(agent->udp_sockets[i].fd, &rfds)) {
        memset(buf, 0, len);
        ret = udp_socket_recvfrom(&agent->udp_sockets[i], addr, buf, len);
        break;
      }
    }
  }

  return ret;
}

static int agent_socket_recv_attempts(Agent* agent, Address* addr, uint8_t* buf, int len, int maxtimes) {
  int ret = -1;
  int i = 0;
  for (i = 0; i < maxtimes; i++) {
    if ((ret = agent_socket_recv(agent, addr, buf, len)) != 0) {
      break;
    }
  }
  return ret;
}

static int agent_socket_send(Agent* agent, Address* addr, const uint8_t* buf, int len) {
  switch (addr->family) {
    case AF_INET6:
      return udp_socket_sendto(&agent->udp_sockets[1], addr, buf, len);
    case AF_INET:
    default:
      return udp_socket_sendto(&agent->udp_sockets[0], addr, buf, len);
  }
  return -1;
}

static int agent_create_host_addr(Agent* agent) {
  int i, j;
  const char* iface_prefx[] = {CONFIG_IFACE_PREFIX};
  IceCandidate* ice_candidate;
  int addr_type[] = {
    AF_INET,
#if CONFIG_IPV6
    AF_INET6,
#endif
  };

  for (i = 0; i < sizeof(addr_type) / sizeof(addr_type[0]); i++) {
    for (j = 0; j < sizeof(iface_prefx) / sizeof(iface_prefx[0]); j++) {
      ice_candidate = agent->local_candidates + agent->local_candidates_count;
      // only copy port and family to addr of ice candidate
      ice_candidate_create(ice_candidate, agent->local_candidates_count, ICE_CANDIDATE_TYPE_HOST,
                           &agent->udp_sockets[i].bind_addr);
      // if resolve host addr, add to local candidate
      if (ports_get_host_addr(&ice_candidate->addr, iface_prefx[j])) {
        agent->local_candidates_count++;
      }
    }
  }

  return 0;
}

static int agent_create_stun_addr(Agent* agent, Address* serv_addr) {
  int ret = -1;
  Address bind_addr;
  if (agent->local_candidates_count >= AGENT_MAX_CANDIDATES) return -1;  // T5
  StunMessage send_msg;
  StunMessage recv_msg;
  memset(&send_msg, 0, sizeof(send_msg));
  memset(&recv_msg, 0, sizeof(recv_msg));

  stun_msg_create(&send_msg, STUN_CLASS_REQUEST | STUN_METHOD_BINDING);

  ret = agent_socket_send(agent, serv_addr, send_msg.buf, send_msg.size);

  if (ret == -1) {
    LOGE("Failed to send STUN Binding Request.");
    return ret;
  }

  ret = agent_socket_recv_attempts(agent, NULL, recv_msg.buf, sizeof(recv_msg.buf), AGENT_STUN_RECV_MAXTIMES);
  if (ret <= 0) {
    LOGD("Failed to receive STUN Binding Response.");
    return ret;
  }

  stun_parse_msg_buf(&recv_msg);
  memcpy(&bind_addr, &recv_msg.mapped_addr, sizeof(Address));
  IceCandidate* ice_candidate = agent->local_candidates + agent->local_candidates_count;
  ice_candidate_create(ice_candidate, agent->local_candidates_count++, ICE_CANDIDATE_TYPE_SRFLX, &bind_addr);
  return ret;
}

// T5: rewritten. Remembers the server and credentials for permissions and
// refreshes, checks the responses, and adds our public address as srflx too.
static int agent_create_turn_addr(Agent* agent, Address* serv_addr, const char* username, const char* credential) {
  int ret = -1;
  uint32_t attr = ntohl(0x11000000);
  uint32_t lifetime = htonl(600);
  StunMessage send_msg;
  StunMessage recv_msg;
  if (!username || !credential || strlen(username) > 64 || strlen(credential) > 64) {
    LOGE("TURN username or password missing or too long");
    return -1;
  }
  if (agent->local_candidates_count + 2 > AGENT_MAX_CANDIDATES) {
    return -1;
  }
  memset(&recv_msg, 0, sizeof(recv_msg));
  memset(&send_msg, 0, sizeof(send_msg));
  stun_msg_create(&send_msg, STUN_CLASS_REQUEST | STUN_METHOD_ALLOCATE);
  stun_msg_write_attr(&send_msg, STUN_ATTR_TYPE_REQUESTED_TRANSPORT, sizeof(attr), (char*)&attr);  // UDP

  if (agent_socket_send(agent, serv_addr, send_msg.buf, send_msg.size) < 0) {
    LOGE("Failed to send TURN Allocate");
    return -1;
  }
  ret = agent_socket_recv_attempts(agent, NULL, recv_msg.buf, sizeof(recv_msg.buf), AGENT_STUN_RECV_MAXTIMES);
  if (ret <= 0) {
    LOGW("No answer from the TURN server");
    return -1;
  }
  recv_msg.size = ret;
  stun_parse_msg_buf(&recv_msg);
  if (recv_msg.stunclass != STUN_CLASS_ERROR || recv_msg.stunmethod != STUN_METHOD_ALLOCATE ||
      recv_msg.error_code != 401 || !recv_msg.nonce[0]) {
    LOGE("Unexpected TURN Allocate answer (%d)", recv_msg.error_code);
    return -1;
  }
  snprintf(agent->turn_realm, sizeof(agent->turn_realm), "%s", recv_msg.realm);
  snprintf(agent->turn_nonce, sizeof(agent->turn_nonce), "%s", recv_msg.nonce);

  memset(&send_msg, 0, sizeof(send_msg));
  stun_msg_create(&send_msg, STUN_CLASS_REQUEST | STUN_METHOD_ALLOCATE);
  stun_msg_write_attr(&send_msg, STUN_ATTR_TYPE_REQUESTED_TRANSPORT, sizeof(attr), (char*)&attr);
  stun_msg_write_attr(&send_msg, STUN_ATTR_TYPE_LIFETIME, sizeof(lifetime), (char*)&lifetime);
  stun_msg_write_attr(&send_msg, STUN_ATTR_TYPE_USERNAME, strlen(username), (char*)username);
  stun_msg_write_attr(&send_msg, STUN_ATTR_TYPE_REALM, strlen(agent->turn_realm), agent->turn_realm);
  stun_msg_write_attr(&send_msg, STUN_ATTR_TYPE_NONCE, strlen(agent->turn_nonce), agent->turn_nonce);
  stun_msg_finish(&send_msg, STUN_CREDENTIAL_LONG_TERM, credential, strlen(credential));
  if (agent_socket_send(agent, serv_addr, send_msg.buf, send_msg.size) < 0) {
    return -1;
  }
  memset(&recv_msg, 0, sizeof(recv_msg));
  ret = agent_socket_recv_attempts(agent, NULL, recv_msg.buf, sizeof(recv_msg.buf), AGENT_STUN_RECV_MAXTIMES);
  if (ret <= 0) {
    LOGW("No answer from the TURN server");
    return -1;
  }
  recv_msg.size = ret;
  stun_parse_msg_buf(&recv_msg);
  if (recv_msg.stunclass != STUN_CLASS_RESPONSE || recv_msg.stunmethod != STUN_METHOD_ALLOCATE ||
      !recv_msg.has_relayed_addr) {
    LOGE("TURN Allocate refused (%d): check the user name and password", recv_msg.error_code);
    return -1;
  }

  agent->turn_ok = 1;
  agent->turn_server = *serv_addr;
  snprintf(agent->turn_user, sizeof(agent->turn_user), "%s", username);
  snprintf(agent->turn_pass, sizeof(agent->turn_pass), "%s", credential);
  agent->turn_perm_count = 0;
  agent->turn_refresh_time = ports_get_epoch_time();

  IceCandidate* ice_candidate = agent->local_candidates + agent->local_candidates_count;
  ice_candidate_create(ice_candidate, agent->local_candidates_count, ICE_CANDIDATE_TYPE_RELAY, &recv_msg.relayed_addr);
  agent->local_candidates_count++;
  LOGI("TURN relay ready");
  return ret;
}

static int agent_turn_mask(const uint8_t* stun, uint8_t* mask) {
  *((uint32_t*)mask) = htonl(MAGIC_COOKIE);
  memcpy(mask + 4, ((const StunHeader*)stun)->transaction_id, 12);
  return 0;
}

static void agent_turn_auth_send(Agent* agent, StunMessage* msg) {
  stun_msg_write_attr(msg, STUN_ATTR_TYPE_USERNAME, strlen(agent->turn_user), agent->turn_user);
  stun_msg_write_attr(msg, STUN_ATTR_TYPE_REALM, strlen(agent->turn_realm), agent->turn_realm);
  stun_msg_write_attr(msg, STUN_ATTR_TYPE_NONCE, strlen(agent->turn_nonce), agent->turn_nonce);
  stun_msg_finish(msg, STUN_CREDENTIAL_LONG_TERM, agent->turn_pass, strlen(agent->turn_pass));
  agent_socket_send(agent, &agent->turn_server, msg->buf, msg->size);
}

static void agent_turn_send_permission(Agent* agent, Address* peer) {
  StunMessage msg;
  uint8_t mask[16];
  char xaddr[32];
  memset(&msg, 0, sizeof(msg));
  stun_msg_create(&msg, STUN_CLASS_REQUEST | STUN_METHOD_CREATE_PERMISSION);
  agent_turn_mask(msg.buf, mask);
  int n = stun_set_mapped_address(xaddr, mask, peer);
  stun_msg_write_attr(&msg, STUN_ATTR_TYPE_XOR_PEER_ADDRESS, n, xaddr);
  agent_turn_auth_send(agent, &msg);
}

static void agent_turn_permit(Agent* agent, Address* peer) {
  for (int i = 0; i < agent->turn_perm_count; i++) {
    if (addr_same_ip(&agent->turn_perms[i], peer)) return;
  }
  if (agent->turn_perm_count >= AGENT_MAX_CANDIDATES) return;
  agent->turn_perms[agent->turn_perm_count++] = *peer;
  agent_turn_send_permission(agent, peer);
}

static void agent_turn_refresh(Agent* agent) {
  uint32_t now = ports_get_epoch_time();
  if (!agent->turn_ok || (uint32_t)(now - agent->turn_refresh_time) < AGENT_TURN_REFRESH_MS) return;
  agent->turn_refresh_time = now;
  StunMessage msg;
  uint32_t lifetime = htonl(600);
  memset(&msg, 0, sizeof(msg));
  stun_msg_create(&msg, STUN_CLASS_REQUEST | STUN_METHOD_REFRESH);
  stun_msg_write_attr(&msg, STUN_ATTR_TYPE_LIFETIME, sizeof(lifetime), (char*)&lifetime);
  agent_turn_auth_send(agent, &msg);
  for (int i = 0; i < agent->turn_perm_count; i++) {  // permissions last 5 minutes
    agent_turn_send_permission(agent, &agent->turn_perms[i]);
  }
}

static void agent_turn_release(Agent* agent) {
  if (!agent->turn_ok) return;
  StunMessage msg;
  uint32_t lifetime = 0;
  memset(&msg, 0, sizeof(msg));
  stun_msg_create(&msg, STUN_CLASS_REQUEST | STUN_METHOD_REFRESH);
  stun_msg_write_attr(&msg, STUN_ATTR_TYPE_LIFETIME, sizeof(lifetime), (char*)&lifetime);
  agent_turn_auth_send(agent, &msg);
  agent->turn_ok = 0;
  memset(agent->turn_pass, 0, sizeof(agent->turn_pass));
}

// Wraps one packet in a TURN Send indication to `peer`.
static int agent_turn_send(Agent* agent, Address* peer, const uint8_t* buf, int len) {
  uint8_t out[1600];
  uint8_t mask[16];
  char xaddr[32];
  if (len < 0 || len > 1500) return -1;
  agent_turn_permit(agent, peer);
  StunHeader* h = (StunHeader*)out;
  h->type = htons(STUN_CLASS_INDICATION | STUN_METHOD_SEND);
  h->magic_cookie = htonl(MAGIC_COOKIE);
  utils_random_bytes((uint8_t*)h->transaction_id, sizeof(h->transaction_id));
  agent_turn_mask(out, mask);
  int n = stun_set_mapped_address(xaddr, mask, peer);
  size_t pos = sizeof(StunHeader);
  StunAttribute* a = (StunAttribute*)(out + pos);
  a->type = htons(STUN_ATTR_TYPE_XOR_PEER_ADDRESS);
  a->length = htons(n);
  memcpy(a->value, xaddr, n);
  pos += sizeof(StunAttribute) + 4 * ((n + 3) / 4);
  a = (StunAttribute*)(out + pos);
  a->type = htons(STUN_ATTR_TYPE_DATA);
  a->length = htons(len);
  memcpy(a->value, buf, len);
  size_t padded = 4 * ((len + 3) / 4);
  memset(a->value + len, 0, padded - len);
  pos += sizeof(StunAttribute) + padded;
  h->length = htons(pos - sizeof(StunHeader));
  return agent_socket_send(agent, &agent->turn_server, out, pos) > 0 ? len : -1;
}

// A packet from the TURN server: a Data indication becomes the peer's packet
// (returned in buf, with addr set to the peer); answers to our requests are
// handled here and 0 is returned.
static int agent_turn_unwrap(Agent* agent, uint8_t* buf, int len, Address* addr) {
  if (len < (int)sizeof(StunHeader) || stun_probe(buf, len) != 0) return 0;
  StunHeader* h = (StunHeader*)buf;
  size_t total = sizeof(StunHeader) + ntohs(h->length);
  if (total > (size_t)len) return 0;
  uint16_t type = ntohs(h->type);
  if (type == (STUN_CLASS_INDICATION | STUN_METHOD_DATA)) {
    uint8_t mask[16];
    Address peer;
    int have_peer = 0;
    uint8_t* data = NULL;
    size_t data_len = 0;
    size_t pos = sizeof(StunHeader);
    agent_turn_mask(buf, mask);
    memset(&peer, 0, sizeof(peer));
    while (pos + sizeof(StunAttribute) <= total) {
      StunAttribute* a = (StunAttribute*)(buf + pos);
      size_t alen = ntohs(a->length);
      if (pos + sizeof(StunAttribute) + alen > total) return 0;
      if (ntohs(a->type) == STUN_ATTR_TYPE_XOR_PEER_ADDRESS && alen >= 8 &&
          (a->value[1] == STUN_FAMILY_IPV4 || alen >= 20)) {
        stun_get_mapped_address(a->value, mask, &peer);
        have_peer = 1;
      } else if (ntohs(a->type) == STUN_ATTR_TYPE_DATA) {
        data = (uint8_t*)a->value;
        data_len = alen;
      }
      pos += sizeof(StunAttribute) + 4 * ((alen + 3) / 4);
    }
    if (!have_peer || !data || data_len == 0) return 0;
    memmove(buf, data, data_len);
    *addr = peer;
    return (int)data_len;
  }
  if (total > STUN_ATTR_BUF_SIZE) return 0;
  StunMessage m;
  memset(&m, 0, sizeof(m));
  memcpy(m.buf, buf, total);
  m.size = total;
  stun_parse_msg_buf(&m);
  if (m.stunclass == STUN_CLASS_ERROR) {
    if (m.error_code == 438 && m.nonce[0] && strcmp(m.nonce, agent->turn_nonce) != 0) {
      // Stale nonce: take the new one and send our permissions again.
      snprintf(agent->turn_nonce, sizeof(agent->turn_nonce), "%s", m.nonce);
      for (int i = 0; i < agent->turn_perm_count; i++) {
        agent_turn_send_permission(agent, &agent->turn_perms[i]);
      }
      agent->turn_refresh_time = ports_get_epoch_time() - AGENT_TURN_REFRESH_MS;  // refresh soon too
    } else {
      LOGW("TURN error %d (method %d)", m.error_code, m.stunmethod);
    }
  }
  return 0;
}

// Sends on a candidate pair: through the relay for relay pairs, else direct.
static int agent_pair_send(Agent* agent, IceCandidatePair* pair, const uint8_t* buf, int len) {
  if (!pair) return -1;
  if (pair->local->type == ICE_CANDIDATE_TYPE_RELAY) {
    if (!agent->turn_ok) return -1;
    return agent_turn_send(agent, &pair->remote->addr, buf, len);
  }
  if (agent->relay_only) return -1;  // never show our address
  return agent_socket_send(agent, &pair->remote->addr, buf, len);
}

void agent_gather_candidate(Agent* agent, const char* urls, const char* username, const char* credential) {
  char* pos;
  int port;
  char hostname[64];
  char addr_string[ADDRSTRLEN];
  int i;
  int addr_type[1] = {AF_INET};  // ipv6 no need stun
  Address resolved_addr;
  memset(hostname, 0, sizeof(hostname));

  if (urls == NULL) {
    agent_create_host_addr(agent);
    return;
  }

  if ((pos = strstr(urls + 5, ":")) == NULL) {
    LOGE("Invalid URL");
    return;
  }

  port = atoi(pos + 1);
  LOGD("port => %s", pos + 1);  // T5: was printf
  if (port <= 0) {
    LOGE("Cannot parse port");
    return;
  }

  {  // T5: bounded
    size_t n = (size_t)(pos - urls - 5);
    if (n >= sizeof(hostname)) {
      LOGE("Host name too long");
      return;
    }
    memcpy(hostname, urls + 5, n);
    hostname[n] = '\0';
  }

  for (i = 0; i < sizeof(addr_type) / sizeof(addr_type[0]); i++) {
    if (ports_resolve_addr(hostname, &resolved_addr) == 0) {
      addr_set_port(&resolved_addr, port);
      addr_to_string(&resolved_addr, addr_string, sizeof(addr_string));
      LOGI("Resolved stun/turn server %s:%d", addr_string, port);

      if (strncmp(urls, "stun:", 5) == 0) {
        LOGD("Create stun addr");
        agent_create_stun_addr(agent, &resolved_addr);
      } else if (strncmp(urls, "turn:", 5) == 0) {
        LOGD("Create turn addr");
        agent_create_turn_addr(agent, &resolved_addr, username, credential);
      }
    }
  }
}

void agent_create_ice_credential(Agent* agent) {
  memset(agent->local_ufrag, 0, sizeof(agent->local_ufrag));
  memset(agent->local_upwd, 0, sizeof(agent->local_upwd));

  utils_random_string(agent->local_ufrag, 4);
  utils_random_string(agent->local_upwd, 24);
}

void agent_get_local_description(Agent* agent, char* description, int length) {
  for (int i = 0; i < agent->local_candidates_count; i++) {
    if (agent->relay_only && agent->local_candidates[i].type != ICE_CANDIDATE_TYPE_RELAY) continue;  // T5
    ice_candidate_to_description(&agent->local_candidates[i], description + strlen(description), length - strlen(description));
  }

  // remove last \n
  description[strlen(description)] = '\0';
  LOGD("local description:\n%s", description);
}

int agent_send(Agent* agent, const uint8_t* buf, int len) {
  return agent_pair_send(agent, agent->nominated_pair, buf, len);  // T5: relay-aware
}

static void agent_create_binding_response(Agent* agent, StunMessage* msg, Address* addr) {
  int size = 0;
  char username[584];
  char mapped_address[32];
  uint8_t mask[16];
  StunHeader* header;
  stun_msg_create(msg, STUN_CLASS_RESPONSE | STUN_METHOD_BINDING);
  header = (StunHeader*)msg->buf;
  memcpy(header->transaction_id, agent->transaction_id, sizeof(header->transaction_id));
  snprintf(username, sizeof(username), "%s:%s", agent->local_ufrag, agent->remote_ufrag);
  *((uint32_t*)mask) = htonl(MAGIC_COOKIE);
  memcpy(mask + 4, agent->transaction_id, sizeof(agent->transaction_id));
  size = stun_set_mapped_address(mapped_address, mask, addr);
  stun_msg_write_attr(msg, STUN_ATTR_TYPE_XOR_MAPPED_ADDRESS, size, mapped_address);
  stun_msg_write_attr(msg, STUN_ATTR_TYPE_USERNAME, strlen(username), username);
  stun_msg_finish(msg, STUN_CREDENTIAL_SHORT_TERM, agent->local_upwd, strlen(agent->local_upwd));
}

static void agent_create_binding_request(Agent* agent, StunMessage* msg) {
  uint64_t tie_breaker = 0;  // always be controlled
  // send binding request
  stun_msg_create(msg, STUN_CLASS_REQUEST | STUN_METHOD_BINDING);
  char username[584];
  memset(username, 0, sizeof(username));
  snprintf(username, sizeof(username), "%s:%s", agent->remote_ufrag, agent->local_ufrag);
  stun_msg_write_attr(msg, STUN_ATTR_TYPE_USERNAME, strlen(username), username);
  stun_msg_write_attr(msg, STUN_ATTR_TYPE_PRIORITY, 4, (char*)&agent->nominated_pair->priority);
  if (agent->mode == AGENT_MODE_CONTROLLING) {
    stun_msg_write_attr(msg, STUN_ATTR_TYPE_USE_CANDIDATE, 0, NULL);
    stun_msg_write_attr(msg, STUN_ATTR_TYPE_ICE_CONTROLLING, 8, (char*)&tie_breaker);
  } else {
    stun_msg_write_attr(msg, STUN_ATTR_TYPE_ICE_CONTROLLED, 8, (char*)&tie_breaker);
  }
  stun_msg_finish(msg, STUN_CREDENTIAL_SHORT_TERM, agent->remote_upwd, strlen(agent->remote_upwd));
}

int agent_send_binding_request(Agent* agent) {
  StunMessage msg;
  StunHeader* header;
  int ret;

  if (agent->nominated_pair == NULL) {
    return -1;
  }

  memset(&msg, 0, sizeof(msg));
  agent_create_binding_request(agent, &msg);
  agent->binding_request_sent_time = ports_get_epoch_time();
  header = (StunHeader*)msg.buf;
  memcpy(agent->binding_request_transaction_id, header->transaction_id,
         sizeof(agent->binding_request_transaction_id));
  agent->binding_request_pending = 1;
  ret = agent_pair_send(agent, agent->nominated_pair, msg.buf, msg.size);  // T5
  return ret;
}

void agent_process_stun_request(Agent* agent, StunMessage* stun_msg, Address* addr) {
  StunMessage msg;
  StunHeader* header;
  switch (stun_msg->stunmethod) {
    case STUN_METHOD_BINDING:
      if (stun_msg_is_valid(stun_msg->buf, stun_msg->size, agent->local_upwd) == 0) {
        header = (StunHeader*)stun_msg->buf;
        memcpy(agent->transaction_id, header->transaction_id, sizeof(header->transaction_id));
        agent_create_binding_response(agent, &msg, addr);
        // T5: answer the way it came (relay or direct), and check that pair next.
        if (agent->rx_via_relay) {
          agent_turn_send(agent, addr, msg.buf, msg.size);
        } else if (!agent->relay_only) {
          agent_socket_send(agent, addr, msg.buf, msg.size);
        }
        if (!agent->selected_pair) {
          for (int i = 0; i < agent->candidate_pairs_num; i++) {
            IceCandidatePair* p = &agent->candidate_pairs[i];
            int relay = p->local->type == ICE_CANDIDATE_TYPE_RELAY;
            if (relay == agent->rx_via_relay && addr_equal(&p->remote->addr, addr) &&
                p->state != ICE_CANDIDATE_STATE_FAILED) {
              agent->triggered_pair = p;
              break;
            }
          }
        }
      }
      break;
    default:
      break;
  }
}

void agent_process_stun_response(Agent* agent, StunMessage* stun_msg) {
  switch (stun_msg->stunmethod) {
    case STUN_METHOD_BINDING:
      if (stun_msg_is_valid(stun_msg->buf, stun_msg->size, agent->remote_upwd) == 0 &&
          agent->binding_request_pending &&
          memcmp(((StunHeader*)stun_msg->buf)->transaction_id,
                 agent->binding_request_transaction_id,
                 sizeof(agent->binding_request_transaction_id)) == 0) {
        agent->nominated_pair->state = ICE_CANDIDATE_STATE_SUCCEEDED;
        agent->binding_request_pending = 0;
      }
      break;
    default:
      break;
  }
}

int agent_recv(Agent* agent, uint8_t* buf, int len) {
  int ret = -1;
  StunMessage stun_msg;
  Address addr;
  agent_turn_refresh(agent);  // T5
  if ((ret = agent_socket_recv(agent, &addr, buf, len)) <= 0) {
    return ret;
  }
  // T5: unwrap what the TURN server relays; in relay-only mode ignore
  // anything that didn't come through it.
  agent->rx_via_relay = 0;
  if (agent->turn_ok && addr_equal(&addr, &agent->turn_server)) {
    if ((ret = agent_turn_unwrap(agent, buf, ret, &addr)) <= 0) {
      return 0;
    }
    agent->rx_via_relay = 1;
  } else if (agent->relay_only) {
    return 0;
  }
  if (stun_probe(buf, ret) == 0) {
    if (ret > (int)sizeof(stun_msg.buf)) {
      return 0;
    }
    memset(&stun_msg, 0, sizeof(stun_msg));
    memcpy(stun_msg.buf, buf, ret);
    stun_msg.size = ret;
    stun_parse_msg_buf(&stun_msg);
    switch (stun_msg.stunclass) {
      case STUN_CLASS_REQUEST:
        agent_process_stun_request(agent, &stun_msg, &addr);
        break;
      case STUN_CLASS_RESPONSE:
        agent_process_stun_response(agent, &stun_msg);
        break;
      default:
        break;
    }
    ret = 0;
  }
  return ret;
}

void agent_set_remote_description(Agent* agent, char* description) {
  /*
  a=ice-ufrag:Iexb
  a=ice-pwd:IexbSoY7JulyMbjKwISsG9
  a=candidate:1 1 UDP 1 36.231.28.50 38143 typ srflx
  */
  int i;

  LOGD("Set remote description:\n%s", description);

  char* line_start = description;
  char* line_end = NULL;

  while ((line_end = strstr(line_start, "\r\n")) != NULL) {
    if (strncmp(line_start, "a=ice-ufrag:", strlen("a=ice-ufrag:")) == 0) {
      {  // T5: bounded
        size_t n = (size_t)(line_end - line_start) - strlen("a=ice-ufrag:");
        if (n > AGENT_REMOTE_CRED_MAX) n = AGENT_REMOTE_CRED_MAX;
        memcpy(agent->remote_ufrag, line_start + strlen("a=ice-ufrag:"), n);
        agent->remote_ufrag[n] = '\0';
      }

    } else if (strncmp(line_start, "a=ice-pwd:", strlen("a=ice-pwd:")) == 0) {
      {  // T5: bounded
        size_t n = (size_t)(line_end - line_start) - strlen("a=ice-pwd:");
        if (n > AGENT_REMOTE_CRED_MAX) n = AGENT_REMOTE_CRED_MAX;
        memcpy(agent->remote_upwd, line_start + strlen("a=ice-pwd:"), n);
        agent->remote_upwd[n] = '\0';
      }

    } else if (strncmp(line_start, "a=candidate:", strlen("a=candidate:")) == 0 &&
               agent->remote_candidates_count < AGENT_MAX_CANDIDATES) {  // T5: bounds
      if (ice_candidate_from_description(&agent->remote_candidates[agent->remote_candidates_count], line_start, line_end) == 0) {
        for (i = 0; i < agent->remote_candidates_count; i++) {
          if (strcmp(agent->remote_candidates[i].foundation, agent->remote_candidates[agent->remote_candidates_count].foundation) == 0) {
            break;
          }
        }
        if (i == agent->remote_candidates_count) {
          agent->remote_candidates_count++;
        }
      }
    }

    line_start = line_end + 2;
  }

  LOGD("remote ufrag: %s", agent->remote_ufrag);
  LOGD("remote upwd: %s", agent->remote_upwd);
}

void agent_update_candidate_pairs(Agent* agent) {
  int i, j;
  char local_addr_string[ADDRSTRLEN];
  char remote_addr_string[ADDRSTRLEN];
  int candidate_pairs_num = agent->candidate_pairs_num;
  // Please set gather candidates before set remote description
  agent->candidate_pairs_num = 0;
  for (i = 0; i < agent->local_candidates_count; i++) {
    if (agent->relay_only && agent->local_candidates[i].type != ICE_CANDIDATE_TYPE_RELAY) {
      continue;  // T5
    }
    for (j = 0; j < agent->remote_candidates_count; j++) {
      if (agent->local_candidates[i].addr.family == agent->remote_candidates[j].addr.family &&
          agent->candidate_pairs_num < AGENT_MAX_CANDIDATE_PAIRS) {  // T5: bounds
        agent->candidate_pairs[agent->candidate_pairs_num].local = &agent->local_candidates[i];
        agent->candidate_pairs[agent->candidate_pairs_num].remote = &agent->remote_candidates[j];
        agent->candidate_pairs[agent->candidate_pairs_num].priority = agent->local_candidates[i].priority + agent->remote_candidates[j].priority;
        agent->candidate_pairs[agent->candidate_pairs_num].state = ICE_CANDIDATE_STATE_FROZEN;
        agent->candidate_pairs_num++;
      }
    }
  }

  // T5: best pairs first (host before srflx before relay), so checks finish sooner.
  for (i = 1; i < agent->candidate_pairs_num; i++) {
    IceCandidatePair tmp = agent->candidate_pairs[i];
    for (j = i - 1; j >= 0 && agent->candidate_pairs[j].priority < tmp.priority; j--) {
      agent->candidate_pairs[j + 1] = agent->candidate_pairs[j];
    }
    agent->candidate_pairs[j + 1] = tmp;
  }
  agent->nominated_pair = NULL;
  agent->triggered_pair = NULL;
  agent->binding_request_pending = 0;
  // T5: let the peer's addresses reach our relay before either side checks.
  if (agent->turn_ok) {
    for (j = 0; j < agent->remote_candidates_count; j++) {
      if (agent->remote_candidates[j].addr.family == AF_INET) agent_turn_permit(agent, &agent->remote_candidates[j].addr);
    }
  }

  if (candidate_pairs_num != agent->candidate_pairs_num) {
    LOGI("candidate pairs num %d:", agent->candidate_pairs_num);
    for (i = 0; i < agent->candidate_pairs_num; i++) {
      addr_to_string(&agent->candidate_pairs[i].local->addr, local_addr_string, sizeof(local_addr_string));
      addr_to_string(&agent->candidate_pairs[i].remote->addr, remote_addr_string, sizeof(remote_addr_string));
      LOGI("[%d] %s > %s", i, local_addr_string, remote_addr_string);
    }
  }
}

int agent_connectivity_check(Agent* agent) {
  char addr_string[ADDRSTRLEN];
  uint8_t buf[1400];

  if (agent_select_candidate_pair(agent) < 0) {
    agent_update_candidate_pairs(agent);
    return -1;
  }
  if (agent->nominated_pair->state != ICE_CANDIDATE_STATE_INPROGRESS) {
    LOGI("nominated pair is not in progress");
    return -1;
  }

  uint32_t now = ports_get_epoch_time();
  if (agent->nominated_pair->last_sent == 0 ||
      (uint32_t)(now - agent->nominated_pair->last_sent) >= AGENT_CHECK_RESEND_MS) {
    agent->nominated_pair->last_sent = now ? now : 1;
    addr_to_string(&agent->nominated_pair->remote->addr, addr_string, sizeof(addr_string));
    LOGD("send binding request to remote ip: %s, port: %d", addr_string, agent->nominated_pair->remote->addr.port);
    agent_send_binding_request(agent);
  }

  agent_recv(agent, buf, sizeof(buf));

  if (agent->nominated_pair->state == ICE_CANDIDATE_STATE_SUCCEEDED) {
    agent->selected_pair = agent->nominated_pair;
    return 0;
  }

  return -1;
}

int agent_select_candidate_pair(Agent* agent) {
  int i;
  // T5: a pair the peer just reached us on goes first.
  IceCandidatePair* t = agent->triggered_pair;
  if (t && t->state != ICE_CANDIDATE_STATE_FAILED) {
    if (agent->nominated_pair != t) {
      if (agent->nominated_pair && agent->nominated_pair->state == ICE_CANDIDATE_STATE_INPROGRESS) {
        agent->nominated_pair->state = ICE_CANDIDATE_STATE_FROZEN;
      }
      agent->nominated_pair = t;
      agent->binding_request_pending = 0;
      if (t->state != ICE_CANDIDATE_STATE_SUCCEEDED) {
        t->state = ICE_CANDIDATE_STATE_INPROGRESS;
        t->check_start = ports_get_epoch_time();
        t->last_sent = 0;
      }
      return 0;
    }
    if (t->state == ICE_CANDIDATE_STATE_INPROGRESS &&
        (uint32_t)(ports_get_epoch_time() - t->check_start) >= AGENT_PAIR_TIMEOUT_MS) {
      t->state = ICE_CANDIDATE_STATE_FAILED;
      agent->triggered_pair = NULL;
    } else {
      return 0;
    }
  }
  for (i = 0; i < agent->candidate_pairs_num; i++) {
    if (agent->candidate_pairs[i].state == ICE_CANDIDATE_STATE_FROZEN) {
      // nominate this pair
      agent->nominated_pair = &agent->candidate_pairs[i];
      agent->candidate_pairs[i].check_start = ports_get_epoch_time();
      agent->candidate_pairs[i].last_sent = 0;
      agent->candidate_pairs[i].state = ICE_CANDIDATE_STATE_INPROGRESS;
      return 0;
    } else if (agent->candidate_pairs[i].state == ICE_CANDIDATE_STATE_INPROGRESS) {
      if ((uint32_t)(ports_get_epoch_time() - agent->candidate_pairs[i].check_start) < AGENT_PAIR_TIMEOUT_MS) {
        return 0;
      }
      agent->candidate_pairs[i].state = ICE_CANDIDATE_STATE_FAILED;
    } else if (agent->candidate_pairs[i].state == ICE_CANDIDATE_STATE_FAILED) {
    } else if (agent->candidate_pairs[i].state == ICE_CANDIDATE_STATE_SUCCEEDED) {
      // agent->selected_pair = &agent->candidate_pairs[i];
      return 0;
    }
  }
  // all candidate pairs are failed
  return -1;
}
