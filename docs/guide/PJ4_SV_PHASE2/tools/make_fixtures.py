#!/usr/bin/env python3
"""Create small, entirely synthetic test inputs for the Phase 2 handoff."""
import json
import math
import struct
from pathlib import Path

from mcap.writer import CompressionType
from mcap_ros2.writer import Writer

ROOT = Path(__file__).resolve().parents[1] / 'fixtures'
SECOND = 10**9
EPOCH = 1_800_000_000 * SECOND
QT = math.sqrt(0.5)
IDENTITY = (0., 0., 0., 1.)
HEADER = 'std_msgs/Header header\n'
DEPS = {'std_msgs/Header': 'builtin_interfaces/Time stamp\nstring frame_id',
        'builtin_interfaces/Time': 'int32 sec\nuint32 nanosec',
        'geometry_msgs/Pose': 'geometry_msgs/Point position\ngeometry_msgs/Quaternion orientation',
        'geometry_msgs/Point': 'float64 x\nfloat64 y\nfloat64 z',
        'geometry_msgs/Quaternion': 'float64 x\nfloat64 y\nfloat64 z\nfloat64 w'}
POSE_STAMPED = HEADER + 'geometry_msgs/Pose pose'
CLOUD = HEADER + 'uint32 height\nuint32 width\nsensor_msgs/PointField[] fields\nbool is_bigendian\nuint32 point_step\nuint32 row_step\nuint8[] data\nbool is_dense'
FIELD = 'string name\nuint32 offset\nuint8 datatype\nuint32 count'
GRID_INFO = 'builtin_interfaces/Time map_load_time\nfloat32 resolution\nuint32 width\nuint32 height\ngeometry_msgs/Pose origin'


def definition(base, deps):
    return base + ''.join('\n================================================================================\nMSG: ' + name + '\n' + desc for name, desc in deps.items()) + '\n'


def vector(p):
    return dict(zip(('x','y','z'),p))


def pose_value(p, q=IDENTITY):
    return {'position':vector(p), 'orientation':dict(zip(('x','y','z','w'),q))}


def write_json(name, data):
    (ROOT/name).write_text(json.dumps(data, ensure_ascii=False, indent=2)+'\n', encoding='utf-8')


def build():
    ROOT.mkdir(exist_ok=True)
    manifest={'fixture_version':1,'synthetic':True,'site_frame':'site_enu','unit':'m','site_clock_epoch_ns':EPOCH,
        'channels_file':'raw_channels.jsonl','normalized_transport':'sensing_site_enu.mcap',
        'rules':{'pose_max_gap_ns':SECOND,'cloud_max_age_ns':250_000_000,'path_max_age_ns':250_000_000,'grid':'retain latest recorded snapshot at or before cursor, show age'},
        'vehicles':[
            {'vehicle_id':'A','model':'fixed_wing','clock_origin_ns':100*SECOND,'session_origin_ns':0,'rate':1,'site_from_local':{'xyz':[0,0,0],'xyzw':IDENTITY}},
            {'vehicle_id':'B','model':'multirotor','clock_origin_ns':700*SECOND,'session_origin_ns':0,'rate':1,'site_from_local':{'xyz':[30,10,0],'xyzw':[0,0,QT,QT]},'body_from_depth':{'xyz':[1,0,0],'xyzw':IDENTITY}},
            {'vehicle_id':'C','model':'vtol','clock_origin_ns':None,'site_from_local':None}],
        'normalized_channels':{'prefix':'/aircraft/<vehicle_id>','all_frame_ids':'site_enu','status_source':'raw_channels.jsonl','note':'C intentionally has no normalized topics. Epoch is synthetic.'}}
    write_json('session.json',manifest)
    raw=[]
    def record(vehicle, stamp, stream, frame, value=None, status='valid'):
        raw.append({'vehicle_id':vehicle,'stream_id':stream,'source_frame':frame,'source_time_ns':stamp,'status':status,'data':value})
    with (ROOT/'sensing_site_enu.mcap').open('wb') as out, Writer(out,compression=CompressionType.NONE) as writer:
        schemas={
          'pose':writer.register_msgdef('geometry_msgs/msg/PoseStamped',definition(POSE_STAMPED,DEPS)),
          'path':writer.register_msgdef('nav_msgs/msg/Path',definition(HEADER+'geometry_msgs/PoseStamped[] poses',{**DEPS,'geometry_msgs/PoseStamped':POSE_STAMPED})),
          'cloud':writer.register_msgdef('sensor_msgs/msg/PointCloud2',definition(CLOUD,{'std_msgs/Header':DEPS['std_msgs/Header'],'builtin_interfaces/Time':DEPS['builtin_interfaces/Time'],'sensor_msgs/PointField':FIELD})),
          'map':writer.register_msgdef('nav_msgs/msg/OccupancyGrid',definition(HEADER+'nav_msgs/MapMetaData info\nint8[] data',{**DEPS,'nav_msgs/MapMetaData':GRID_INFO}))}
        writer.add_metadata('session',{'site_frame':'site_enu','synthetic':'true','raw_index':'raw_channels.jsonl'})
        for t in range(5):
            ns=EPOCH+t*SECOND
            stamp={'sec':ns//SECOND,'nanosec':ns%SECOND}
            header={'stamp':stamp,'frame_id':'site_enu'}
            def send(vehicle, kind, data):
                writer.write_message('/aircraft/'+vehicle+'/'+kind,schemas[kind],{'header':header,**data},log_time=ns,publish_time=ns,sequence=t)
            def cloud(vehicle, pts):
                send(vehicle,'cloud',{'height':1,'width':len(pts),'is_bigendian':False,'point_step':12,'row_step':len(pts)*12,'is_dense':True,
                    'fields':[{'name':name,'offset':i*4,'datatype':7,'count':1} for i,name in enumerate(('x','y','z'))],
                    'data':list(b''.join(struct.pack('<fff',*p) for p in pts))})
            ta,tb=(100+t)*SECOND,(700+t)*SECOND
            aa=[20+t,14,4]
            record('A',ta,'pose','A/local',{'xyz':aa,'xyzw':IDENTITY})
            send('A','pose',{'pose':pose_value(aa)})
            pa=[[23+t,16,4]]
            record('A',ta,'cloud','A/local',{'points_xyz':pa})
            cloud('A',pa)
            bb=[2+t,3,4]
            record('B',tb,'pose','B/local',{'xyz':bb,'xyzw':IDENTITY})
            send('B','pose',{'pose':pose_value([27,12+t,4],[0,0,QT,QT])})
            if t==2:
                record('B',tb,'cloud','B/depth',status='missing')
                record('B',tb,'path','B/local',status='missing')
            else:
                points=[] if t==3 else [[2,1,0],[2,1,1]]
                record('B',tb,'cloud','B/depth',{'points_xyz':points},'empty' if t==3 else 'valid')
                cloud('B',[] if t==3 else [[26,15+t,4],[26,15+t,5]])
                coords=[bb,[5+t,2,4],[6+t,1,4]]
                record('B',tb,'path','B/local',{'points_xyz':coords,'semantic':'planned_polyline'})
                site=[[30-y,10+x,z] for x,y,z in coords]
                send('B','path',{'poses':[{'header':header,'pose':pose_value(p,[0,0,QT,QT])} for p in site]})
            if t in (1,4):
                cells=[-1,0,100,0,100 if t==4 else 0,-1]
                record('B',tb,'map','site_enu',{'resolution_m':1,'width':3,'height':2,'origin_xyz':[24,13,0],'row_major_cells':cells})
                send('B','map',{'info':{'map_load_time':stamp,'resolution':1.,'width':3,'height':2,'origin':pose_value([24,13,0])},'data':cells})
            if t==1:
                record('B',tb,'inflated_boxes','site_enu',{'min_xyz_and_size_xyz':[[25,14,0,2,2,2]],'source':'synthetic_airborne_publisher'})
            record('C',(900+t)*SECOND,'pose','C/local',{'xyz':[t,4,8],'xyzw':IDENTITY})
    (ROOT/'raw_channels.jsonl').write_text(''.join(json.dumps(x,separators=(',',':'))+'\n' for x in raw),encoding='utf-8')
    # The three packets exercise the known offline layouts, not the network transport.
    odo=struct.pack('<BBh7d',0xbf,0xf1,60,1,2,3,0,0,0,1)
    boxes=struct.pack('<BBh6f',0xbf,0x3d,28,2,4,0,1,2,3)
    path=struct.pack('<BBh6f',0xbf,0xe1,28,1,2,3,3,4,3)
    (ROOT/'legacy_diff_ego_synthetic.bin').write_bytes(odo+boxes+path)
    print('Wrote',len(raw),'indexed source records and',len(odo+boxes+path),'legacy bytes')

if __name__=='__main__':
    build()
