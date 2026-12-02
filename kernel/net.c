#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"
#include "fs.h"
#include "sleeplock.h"
#include "file.h"
#include "net.h"

// xv6's ethernet and IP addresses
static uint8 local_mac[ETHADDR_LEN] = { 0x52, 0x54, 0x00, 0x12, 0x34, 0x56 };
static uint32 local_ip = MAKE_IP_ADDR(10, 0, 2, 15);

// qemu host's ethernet address.
static uint8 host_mac[ETHADDR_LEN] = { 0x52, 0x55, 0x0a, 0x00, 0x02, 0x02 };

static struct spinlock netlock;

# define NUM_OF_PACKETS 16 //We support a buffer of 16 packets for each port, registered via sys_bind
# define AVAILABLE_PORTS 10 //currently we support 10 ports, for which incoming packets can be queued

int bind_ports[AVAILABLE_PORTS]; //for tracking registered ports, via sys_bind


//information stored for each packet
struct packet {
  char *buf; //payload
  int len;   //payload length
  uint16 sport; //source udp port, needed for sys_recv, did I receive packets from right source port
  uint32 sip;   //source ip, needed for sys_recv, did I receive packets from right source ip
};


//circular buffer queue for holding the packets
struct packet_buffer{
  int head;
  int tail;
  struct packet packets[NUM_OF_PACKETS];
};

//for each port registed via sys_bind, an array is reserved for arrival of packets, upto 16max
struct packet_buffer buffer_ring[AVAILABLE_PORTS];

static int
isPortBind(int port) {
  for (int i = 0; i < AVAILABLE_PORTS; ++i) {
    if (bind_ports[i] == port) {
      return 1;
    }
  }
  return 0;
}

static int
getBindPortIndex(int port) {
  for (int i = 0; i < AVAILABLE_PORTS; ++i) {
    if (bind_ports[i] == port) {
      return i;
    }
  }
  return -1;
}

void
netinit(void)
{
  initlock(&netlock, "netlock");
}


//
// bind(int port)
// prepare to receive UDP packets address to the port,
// i.e. allocate any queues &c needed.
//
uint64
sys_bind(void)
{
  int port;
  argint(0, &port);
  //allocate a buffer_ring for port
  acquire(&netlock);
  for (int i = 0; i < AVAILABLE_PORTS; ++i) {
    if (bind_ports[i] == 0) {
      bind_ports[i] = port;
      buffer_ring[i].head = 0;
      buffer_ring[i].tail = 0;
      release(&netlock);
      return 0;
    }
  }
  release(&netlock);
  return -1;
}

//
// unbind(int port)
// release any resources previously created by bind(port);
// from now on UDP packets addressed to port should be dropped.
//
uint64
sys_unbind(void)
{
  int port;
  argint(0, &port);
  acquire(&netlock);
  for (int i = 0; i < AVAILABLE_PORTS; ++i) {
    if (bind_ports[i] == port) {
      bind_ports[i] = 0;
      release(&netlock);
      return 0;
    }
  }
  release(&netlock);
  return 0;
}

//
// recv(int dport, int *src, short *sport, char *buf, int maxlen)
// if there's a received UDP packet already queued that was
// addressed to dport, then return it.
// otherwise wait for such a packet.
//
// sets *src to the IP source address.
// sets *sport to the UDP source port.
// copies up to maxlen bytes of UDP payload to buf.
// returns the number of bytes copied,
// and -1 if there was an error.
//
// dport, *src, and *sport are host byte order.
// bind(dport) must previously have been called.
//
uint64
sys_recv(void)
{
  int dport;
  uint64 src;
  uint64 sport;
  uint64 buf;
  int maxlen;
  struct proc *p = myproc();

  // recv(int dport, int *src, short *sport, char *buf, int maxlen)
  // recv stores the sender's information so that it can respond to the correct sender
  argint(0, &dport);
  argaddr(1, &src);
  argaddr(2, &sport);
  argaddr(3, &buf);
  argint(4, &maxlen);

  acquire(&netlock);
  int bindPortIndex = getBindPortIndex(dport);
  if (bindPortIndex == -1) {
    return -1;
  }

  int head = buffer_ring[bindPortIndex].head;

  while(head == buffer_ring[bindPortIndex].tail) {
    //sleep until packets for this port arrive
    sleep((void *)&(buffer_ring[bindPortIndex]), &netlock);
  }

  //copy source ip stored kernel buffer to userspace source ip, so use copyout
  if(copyout(p->pagetable, src, (char *)&(buffer_ring[bindPortIndex].packets[head].sip), 4) < 0){
    printf("recv: copyin failed\n");
    release(&netlock);
    return -1;
  }

  //copy sport stored kernel buffer userspace sport, so use copyout
  if(copyout(p->pagetable, sport, (char *)&(buffer_ring[bindPortIndex].packets[head].sport), 2) < 0){
    printf("recv: copyin failed\n");
    release(&netlock);
    return -1;
  }

  uint64 result = 0; //num of bytes copied
  if (maxlen <= buffer_ring[bindPortIndex].packets[head].len) {
    result = maxlen;
    //copy buffer from kernel to userspace, so use copyout
    if(copyout(p->pagetable, buf, buffer_ring[bindPortIndex].packets[head].buf, result) < 0){
      printf("recv: copyin failed\n");
      release(&netlock);
      return -1;
    }
  }
  else {
    result = buffer_ring[bindPortIndex].packets[head].len;
    //copy buffer from kernel to userspace, so use copyout
    if(copyout(p->pagetable, buf, buffer_ring[bindPortIndex].packets[head].buf, result) < 0){
      printf("recv: copyin failed, less than maxLen\n");
      release(&netlock);
      return -1;
    }
  }
  //free packets that have been copied over or have been dropped.
  //address to kfree must be alinged
  uint64 addr = (uint64)buffer_ring[bindPortIndex].packets[head].buf;
  kfree((void *)PGROUNDDOWN(addr));
  buffer_ring[bindPortIndex].packets[head].buf = 0;
  buffer_ring[bindPortIndex].packets[head].len = 0;
  buffer_ring[bindPortIndex].packets[head].sport = 0;
  buffer_ring[bindPortIndex].packets[head].sip = 0;
  buffer_ring[bindPortIndex].head = (head + 1) % NUM_OF_PACKETS;

  release(&netlock);
  return result;
}

// This code is lifted from FreeBSD's ping.c, and is copyright by the Regents
// of the University of California.
static unsigned short
in_cksum(const unsigned char *addr, int len)
{
  int nleft = len;
  const unsigned short *w = (const unsigned short *)addr;
  unsigned int sum = 0;
  unsigned short answer = 0;

  /*
   * Our algorithm is simple, using a 32 bit accumulator (sum), we add
   * sequential 16 bit words to it, and at the end, fold back all the
   * carry bits from the top 16 bits into the lower 16 bits.
   */
  while (nleft > 1)  {
    sum += *w++;
    nleft -= 2;
  }

  /* mop up an odd byte, if necessary */
  if (nleft == 1) {
    *(unsigned char *)(&answer) = *(const unsigned char *)w;
    sum += answer;
  }

  /* add back carry outs from top 16 bits to low 16 bits */
  sum = (sum & 0xffff) + (sum >> 16);
  sum += (sum >> 16);
  /* guaranteed now that the lower 16 bits of sum are correct */

  answer = ~sum; /* truncate to 16 bits */
  return answer;
}

//
// send(int sport, int dst, int dport, char *buf, int len)
//
uint64
sys_send(void)
{
  struct proc *p = myproc();
  int sport;
  int dst;
  int dport;
  uint64 bufaddr;
  int len;

  argint(0, &sport);
  argint(1, &dst);
  argint(2, &dport);
  argaddr(3, &bufaddr);
  argint(4, &len);

  int total = len + sizeof(struct eth) + sizeof(struct ip) + sizeof(struct udp);
  if(total > PGSIZE)
    return -1;

  char *buf = kalloc();
  if(buf == 0){
    printf("sys_send: kalloc failed\n");
    return -1;
  }
  memset(buf, 0, PGSIZE);

  struct eth *eth = (struct eth *) buf;
  memmove(eth->dhost, host_mac, ETHADDR_LEN);
  memmove(eth->shost, local_mac, ETHADDR_LEN);
  eth->type = htons(ETHTYPE_IP);

  struct ip *ip = (struct ip *)(eth + 1);
  ip->ip_vhl = 0x45; // version 4, header length 4*5
  ip->ip_tos = 0;
  ip->ip_len = htons(sizeof(struct ip) + sizeof(struct udp) + len);
  ip->ip_id = 0;
  ip->ip_off = 0;
  ip->ip_ttl = 100;
  ip->ip_p = IPPROTO_UDP;
  ip->ip_src = htonl(local_ip);
  ip->ip_dst = htonl(dst);
  ip->ip_sum = in_cksum((unsigned char *)ip, sizeof(*ip));

  struct udp *udp = (struct udp *)(ip + 1);
  udp->sport = htons(sport);
  udp->dport = htons(dport);
  udp->ulen = htons(len + sizeof(struct udp));

  char *payload = (char *)(udp + 1);
  if(copyin(p->pagetable, payload, bufaddr, len) < 0){
    kfree(buf);
    printf("send: copyin failed\n");
    return -1;
  }

  e1000_transmit(buf, total);

  return 0;
}

void
ip_rx(char *buf, int len)
{
  // don't delete this printf; make grade depends on it.
  static int seen_ip = 0;
  if(seen_ip == 0)
    printf("ip_rx: received an IP packet\n");
  seen_ip = 1;

  //check if packet is udp and port is bind else reject it
  struct eth *eth = (struct eth *) buf;
  struct ip *ip = (struct ip *)(eth + 1);
  if (ip->ip_p != IPPROTO_UDP) {
    return;
  }

  acquire(&netlock);
  struct udp *udp = (struct udp *)(ip + 1);
  int udp_dport = ntohs(udp->dport);
  if (!isPortBind(udp_dport)) {
    //free pages allocated for payload from ports the are not binded.
    kfree((void*)buf);
    release(&netlock);
    return;
  }

  //save the packet where receive can find it.
  int bindPortIndex = getBindPortIndex(udp_dport);
  int tail = buffer_ring[bindPortIndex].tail;
  printf("ip_rx: dport = %d, sport = %d\n", udp_dport, ntohs(udp->sport));
  if (((tail + 1) % NUM_OF_PACKETS) == buffer_ring[bindPortIndex].head){
    //buffer is full we cannot save no more
    //we are waiting for recv to consume, hence drop the remaining packets
    release(&netlock);
    return;
  }

  //store the payload in the buffer for the respective port
  int payloadSize = ntohs(udp->ulen) - sizeof(struct udp);
  char *payload = (char *)(udp + 1);
  buffer_ring[bindPortIndex].packets[tail].buf = payload;
  buffer_ring[bindPortIndex].packets[tail].len = payloadSize;
  buffer_ring[bindPortIndex].packets[tail].sport = ntohs(udp->sport);
  buffer_ring[bindPortIndex].packets[tail].sip = ntohl(ip->ip_src);
  buffer_ring[bindPortIndex].tail = (tail + 1) % NUM_OF_PACKETS;

  //wake up the processes waiting of packets for this port
  wakeup((void *)&(buffer_ring[bindPortIndex]));
  release(&netlock);
  return;
}

//
// send an ARP reply packet to tell qemu to map
// xv6's ip address to its ethernet address.
// this is the bare minimum needed to persuade
// qemu to send IP packets to xv6; the real ARP
// protocol is more complex.
//
void
arp_rx(char *inbuf)
{
  static int seen_arp = 0;

  if(seen_arp){
    kfree(inbuf);
    return;
  }
  printf("arp_rx: received an ARP packet\n");
  seen_arp = 1;

  struct eth *ineth = (struct eth *) inbuf;
  struct arp *inarp = (struct arp *) (ineth + 1);

  char *buf = kalloc();
  if(buf == 0)
    panic("send_arp_reply");
  
  struct eth *eth = (struct eth *) buf;
  memmove(eth->dhost, ineth->shost, ETHADDR_LEN); // ethernet destination = query source
  memmove(eth->shost, local_mac, ETHADDR_LEN); // ethernet source = xv6's ethernet address
  eth->type = htons(ETHTYPE_ARP);

  struct arp *arp = (struct arp *)(eth + 1);
  arp->hrd = htons(ARP_HRD_ETHER);
  arp->pro = htons(ETHTYPE_IP);
  arp->hln = ETHADDR_LEN;
  arp->pln = sizeof(uint32);
  arp->op = htons(ARP_OP_REPLY);

  memmove(arp->sha, local_mac, ETHADDR_LEN);
  arp->sip = htonl(local_ip);
  memmove(arp->tha, ineth->shost, ETHADDR_LEN);
  arp->tip = inarp->sip;

  e1000_transmit(buf, sizeof(*eth) + sizeof(*arp));

  kfree(inbuf);
}

void
net_rx(char *buf, int len)
{
  struct eth *eth = (struct eth *) buf;

  if(len >= sizeof(struct eth) + sizeof(struct arp) &&
     ntohs(eth->type) == ETHTYPE_ARP){
    arp_rx(buf);
  } else if(len >= sizeof(struct eth) + sizeof(struct ip) &&
     ntohs(eth->type) == ETHTYPE_IP){
    ip_rx(buf, len);
  } else {
    kfree(buf);
  }
}
