#!/usr/bin/env python3
"""Read the sample through the MCAP ROS 2 decoder and check independent values."""
import collections
import csv
import importlib.util
import json
import math
import struct
from pathlib import Path

from mcap.reader import make_reader
from mcap_ros2.decoder import DecoderFactory

HERE = Path(__file__).resolve().parents[1]
FIX = HERE/'fixtures'
expected = json.loads((FIX/'expected.json').read_text(encoding='utf-8'))
manifest = json.loads((FIX/'session.json').read_text(encoding='utf-8'))
source = [json.loads(line) for line in (FIX/'raw_channels.jsonl').read_text(encoding='utf-8').splitlines()]
by_source = {(r['vehicle_id'],r['source_time_ns'],r['stream_id']):r for r in source}
assert len(by_source)==len(source)==33
origin = manifest['site_clock_epoch_ns']
rows = {}
counts = collections.Counter()
with (FIX/'sensing_site_enu.mcap').open('rb') as data:
    reader = make_reader(data,decoder_factories=[DecoderFactory()],validate_crcs=True)
    assert reader.get_header().profile == 'ros2'
    for schema,channel,message,decoded in reader.iter_decoded_messages():
        assert schema.encoding == 'ros2msg' and channel.message_encoding == 'cdr'
        assert decoded.header.frame_id == 'site_enu'
        stamp = decoded.header.stamp
        assert stamp.sec*10**9+stamp.nanosec==message.log_time==message.publish_time
        t = (message.log_time-origin)//10**9
        assert 0<=t<=4 and (message.log_time-origin)%10**9==0
        counts[channel.topic]+=1
        rows[(channel.topic,t)]=decoded
assert counts == {'/aircraft/A/pose':5,'/aircraft/A/cloud':5,'/aircraft/B/pose':5,'/aircraft/B/cloud':4,'/aircraft/B/path':4,'/aircraft/B/map':2}

def xyz(v):
    return [v.x,v.y,v.z]

b = rows['/aircraft/B/pose',1].pose
exp = expected['one_second']
assert xyz(b.position) == exp['B_position']
assert math.isclose(b.orientation.z,math.sqrt(.5))
assert xyz(rows['/aircraft/A/pose',1].pose.position)==exp['A_position']
poly = rows['/aircraft/B/path',1].poses
assert xyz(poly[0].pose.position)==exp['B_planner_path_start']
assert xyz(poly[-1].pose.position)==exp['B_planner_path_end']
cloud = rows['/aircraft/B/cloud',1]
assert cloud.width==exp['B_raw_count'] and cloud.point_step==12
assert list(struct.unpack_from('<fff',bytes(cloud.data)))==exp['B_first_depth_point']
assert list(struct.unpack_from('<fff',bytes(rows['/aircraft/B/cloud',4].data)))==expected['four_seconds']['B_first_depth_point']
assert ('/aircraft/B/cloud',2) not in rows and ('/aircraft/B/path',2) not in rows
assert rows['/aircraft/B/cloud',3].width==0 and len(rows['/aircraft/B/cloud',3].data)==0
assert by_source['B',702*10**9,'cloud']['status']=='missing'
assert by_source['B',703*10**9,'cloud']['status']=='empty'
assert rows['/aircraft/B/map',1].data==exp['B_grid_row_major']
assert rows['/aircraft/B/map',4].data==expected['four_seconds']['B_grid_row_major']
assert math.isclose(min(math.dist(xyz(rows['/aircraft/A/pose',t].pose.position),xyz(rows['/aircraft/B/pose',t].pose.position)) for t in range(5)),expected['four_seconds']['AB_sampled_min_spatial_m'])
assert by_source['B',701*10**9,'inflated_boxes']['data']['min_xyz_and_size_xyz'][0] == exp['B_inflated_box_min_xyz']+exp['B_inflated_box_full_size_xyz']
spec = importlib.util.spec_from_file_location('original_decoder',HERE/'references/decode_diff_ego.py')
decoder = importlib.util.module_from_spec(spec)
spec.loader.exec_module(decoder)
frames = decoder.decode(FIX/'legacy_diff_ego_synthetic.bin')
assert [i for i,_,_ in frames]==expected['legacy']['packet_offsets']
assert [format(k,'02X') for _,k,_ in frames]==expected['legacy']['packet_types_hex']
assert frames[1][2].tolist()==[[2.,4.,0.,1.,2.,3.]] and frames[2][2].tolist()==[[1.,2.,3.],[3.,4.,3.]]
with (FIX/'phase1/combined_flight.csv').open() as f:
    phase1 = {float(r['time_s']):r for r in csv.DictReader(f)}
assert float(phase1[2]['elevator_command_deg'])==12 and float(phase1[2]['elevator_feedback_deg'])==10
assert not phase1[4]['esc_1_rpm'] and float(phase1[4]['battery_volt_v'])==23.9
print('Verified',len(rows),'CDR messages,',len(source),'source records, legacy decoder, and phase 1 checkpoints.')
