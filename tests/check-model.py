"""Integration checks against the actual compiled NS-3 simulation (no extra packages)."""
import argparse
import csv
import json
import os
from pathlib import Path
import subprocess
import tempfile
import xml.etree.ElementTree as ET


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--binary', required=True, type=Path)
args = parser.parse_args()
binary = args.binary.expanduser().resolve()
env = dict(os.environ)
env['LD_LIBRARY_PATH'] = str(binary.parent.parent / 'lib') + ':' + env.get('LD_LIBRARY_PATH', '')


def run(name, **options):
    params = dict(duration=3, rate1='512kbps', rate2='512kbps', ber=0,
                  animation=0, webAnim=1, pcap=0, RngRun=1)
    params.update(options)
    with tempfile.TemporaryDirectory(prefix='queue-model-') as directory:
        process = subprocess.run([str(binary)] + [f'--{k}={v}' for k, v in params.items()],
                                 cwd=directory, env=env, text=True, capture_output=True, timeout=45)
        assert process.returncode == 0, f'{name}: {process.stdout}\n{process.stderr}'
        root = Path(directory)
        def rows(filename, key):
            with (root / 'results' / filename).open() as stream:
                return {row[key]: row for row in csv.DictReader(stream)}
        result = dict(source=rows('source-results.csv', 'sourceId'),
                      links=rows('link-results.csv', 'link'),
                      arq=rows('arq-results.csv', 'link'))
        if params['webAnim']:
            result['trace'] = json.loads((root / 'results/anim-trace.json').read_text())
        if params['animation']:
            result['xml'] = ET.parse(root / 'multipath-queue.xml').getroot()
        return result


def number(row, key):
    return int(row[key])


clean = run('no BER', animation=1)
for row in clean['source'].values():
    assert number(row, 'txPackets') > 0
    assert number(row, 'rxPackets') == number(row, 'txPackets')
for row in clean['arq'].values():
    assert number(row, 'errors') == number(row, 'retries') == 0
links = clean['links']
tx = lambda name: number(links[name], 'txPackets')
# Conservation at actual joins/splits and the common final queue.
assert tx('pc1_input') == tx('pc1_top') + tx('middle_input') + tx('pc1_bottom_split')
assert tx('bottom_input') == tx('pc2_input') + tx('pc1_bottom_split')
assert tx('top2_service') == tx('top3_input') + tx('top_to_bottom')
assert tx('bottom2_service') == tx('middle_to_bottom2') + tx('bottom_BER')
assert tx('bottom3_input') == tx('top_to_bottom') + tx('bottom2_service')
assert tx('final_service') == tx('top3_service') + tx('bottom3_service')
assert tx('final_service') == sum(number(r, 'rxPackets') for r in clean['source'].values())
assert all(tx(name) > 0 for name in ['top3_input', 'top_to_bottom', 'middle_input', 'bottom_input'])
trace = clean['trace']
assert sum(n['kind'] == 0 for n in trace['nodes']) == 8
assert sum(n['kind'] == 1 for n in trace['nodes']) == 2
assert sum(n['kind'] == 2 for n in trace['nodes']) == 1
assert sum(l['lossy'] for l in trace['links']) == 2
assert len(trace['summary']) == 2
pc2_links = {l['id'] for l in trace['links'] if l['name'] in {
    'pc2_input', 'bottom_input', 'bottom_BER', 'bottom2_service',
    'bottom3_input', 'bottom3_service', 'final_service'}}
assert all(event[1] in pc2_links for event in trace['events'] if event[2] == 2)
for snapshot in trace['snapshots']:
    assert max(snapshot[1]) <= 100
descriptions = {e.get('descr') for e in clean['xml'].iter('nu') if e.get('p') == 'd'}
assert {'PC1', 'PC2', 'R1', 'R2', 'R3', 'R4', 'R5', 'R6', 'R7',
        'R8', 'Server'} <= descriptions
print('PASS: topology, all joins, source isolation, queue limits, valid XML/JSON; BER=0 delivers all')

failed = run('all BER, ARQ off', ber=1, arq=0, splitTop=1, splitMiddle=0)
for row in failed['source'].values():
    assert number(row, 'rxPackets') == 0
for row in failed['arq'].values():
    assert number(row, 'errors') > 0 and number(row, 'retries') == 0
print('PASS: BER=1 without ARQ loses all affected data')

limited = run('all BER, two retries', ber=1, maxRetries=2, splitTop=1, splitMiddle=0)
for source, branch in [('1', 'top'), ('2', 'bottom')]:
    generated = number(limited['source'][source], 'txPackets')
    row = limited['arq'][branch]
    assert number(limited['source'][source], 'rxPackets') == 0
    assert number(row, 'errors') == generated * 3
    assert number(row, 'retries') == generated * 2
    assert number(row, 'exhausted') == generated
    assert number(row, 'nackSent') == number(row, 'nackReceived') == generated * 3
    assert number(row, 'timeoutRetries') == 0
    for suffix in ('up', 'return', 'sender') if branch == 'top' else ('down', 'return', 'sender'):
        assert number(limited['links'][f'{branch}_nack_{suffix}'], 'rxPackets') == generated * 3
print('PASS: physical NACK loops and exact retransmission budget (no infinite feedback)')

for broken in ('top', 'bottom'):
    isolated = run(f'{broken} BER only', topBer=int(broken == 'top'), bottomBer=int(broken == 'bottom'),
                   splitTop=1, splitMiddle=0, maxRetries=0)
    bad_source = '1' if broken == 'top' else '2'
    good_source = '2' if broken == 'top' else '1'
    assert number(isolated['source'][bad_source], 'rxPackets') == 0
    good = isolated['source'][good_source]
    assert number(good, 'rxPackets') == number(good, 'txPackets') > 0
    assert number(isolated['arq'][broken], 'retries') == 0
print('PASS: independent top/bottom BER settings; maxRetries=0 sends no retries')

common = dict(ber='1e-4', rate1='2Mbps', rate2='2Mbps', splitTop=1, splitMiddle=0)
without = run('recovery baseline', arq=0, **common)
with_arq = run('recovery ARQ', arq=1, **common)
for source in ('1', '2'):
    assert number(with_arq['source'][source], 'rxPackets') > number(without['source'][source], 'rxPackets')
for row in with_arq['arq'].values():
    assert number(row, 'retries') > 0
print('PASS: actual ARQ increases delivery on both lossy branches')

overload = run('finite queues under overload', rate1='200Mbps', rate2='200Mbps', queueSize='2p',
               arq=0, webAnim=0)
assert sum(number(r, 'queueDrops') for r in overload['links'].values()) > 0
assert sum(number(r, 'lostPackets') for r in overload['source'].values()) > 0
print('PASS: overload causes recorded finite-FIFO drops; trace-disabled run works')
