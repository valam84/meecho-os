#!/bin/bash
#
# Does the rtl8169 stand catch anything?  Each mutation puts one defect into
# a COPY of the driver, and run.sh on that copy has to fail.  The first six
# are how the driver was before the stand (2026-12-31).
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
SRC=$HERE/../../../minix/drivers/net/rtl8169
W=${TMPDIR:-/tmp}/rtl8169-mutate
caught=0 missed=0

mutate() {	# name perl-expression
	rm -rf "$W"
	cp -r "$SRC" "$W"
	perl -0pi -e "$2" "$W/rtl8169.c"
	if cmp -s "$SRC/rtl8169.c" "$W/rtl8169.c"; then
		echo "BAD   $1: the mutation changed nothing"
		missed=$((missed + 1))
	elif SRC=$W OBJ=$W.obj sh "$HERE/run.sh" > "$W.log" 2>&1; then
		echo "MISS  $1"
		missed=$((missed + 1))
	else
		echo "ok    $1 ($(grep -m1 -aE 'FAIL|PANIC|error' "$W.log" |
		    cut -c1-70))"
		caught=$((caught + 1))
	fi
}

mutate master	's/cr \|= PCI_CR_MAST_EN \|/cr |=/'
mutate message	's/rl_outw\(rep->re_base_port, RL_IMR, (0|RE_INTR_MASK)\);//g'
mutate early	's/(\trl_outl\(port, RL_RDSAR_HI.*?p_tx_desc\);\n)(.*?RL_CR_TE\);\n)/$2$1/s'
mutate reset	's/(did not|failed to) complete\\n"\);\n\trl_init_ring\(rep\);/$1 complete\\n");\n\tif (rep->re_rx_desc[0].status == 0xa5a5a5a5) rl_init_ring(rep);/'
mutate linkdown	's/\t\t\trep->re_link_up = link_up;\n//'
mutate gate	's/>=\n\t    RL_TCR_HWVER_RTL8168G/== 1/'
mutate short	's/totlen >= NDEV_ETH_PACKET_MIN \+ NDEV_ETH_PACKET_CRC &&//'
mutate damaged	's/!\(rxstat & DESC_RX_RES\) &&//'
mutate piece	's/\(rxstat & \(DESC_FS \| DESC_LS\)\) == \(DESC_FS \| DESC_LS\) &&//'
mutate crc	's/packlen = totlen - NDEV_ETH_PACKET_CRC/packlen = totlen/'
mutate rxring	's/desc->status = \(d == N_RX_DESC - 1 \? DESC_EOR : 0\)/desc->status = 0/'
mutate txring	's/DESC_EOR \| DESC_OWN \| DESC_FS/DESC_OWN | DESC_FS/'
mutate txtail	's/rep->re_tx_tail = \(tx_tail \+ 1\) % N_TX_DESC;//'
mutate address	's/RL_9346CR_EEM_CONFIG\);\n\tw = 0/RL_9346CR_EEM_NORMAL);\n\tw = 0/'
mutate gone	's/ \|\| isr == 0xffff//'

echo "$caught caught, $missed missed"
[ $missed = 0 ]
