"""API0 owned-query stdout witness. First observation is an upper bound only."""
import fcntl,json,math,os,stat,time
from pathlib import Path
SCHEMA='owned_query_stdout_capture_v2'
ROLE='shadow_probe600'
PERIOD_NS=100000000
MAX_ROWS=8192
MAX_READ_PER_SCAN=65536
MAX_TOTAL_READ=4*1024*1024
WHITE=b' \t\r\v\f\x1c\x1d\x1e\x1f'
RESPONSES=(b'sat',b'unsat',b'unknown')

def query_clock(timeout_s,clock=time.monotonic_ns):
 if isinstance(timeout_s,bool) or not isinstance(timeout_s,(int,float)) or not math.isfinite(timeout_s) or timeout_s<=0:
  raise ValueError('invalid query budget')
 duration=int(timeout_s*1000000000)
 if duration!=timeout_s*1000000000:raise ValueError('budget not exact integer ns')
 start=clock()
 if type(start)is not int or start<=0:raise ValueError('invalid query clock')
 return {'clock':'CLOCK_MONOTONIC','query_start_ns':start,'query_deadline_ns':start+duration,'query_budget_ns':duration}

def owned_process(pid):
 """Capture-only UID/PID/start binding; old native.process stays unchanged."""
 try:
  raw=Path('/proc',str(pid),'stat').read_text();fields=raw[raw.rfind(')')+2:].split()
  status=Path('/proc',str(pid),'status').read_text().splitlines()
  values=next(line.split()[1:] for line in status if line.startswith('Uid:'))
  real,effective=int(values[0]),int(values[1])
  return {'pid':pid,'start_ticks':fields[19],'state':fields[0],'uid':real,'euid':effective}
 except (OSError,ValueError,IndexError,StopIteration):return None

class StdoutCapture:
 def __init__(self,job,directory,root_pid,writer_fd,clock_info,*,reader,clock=time.monotonic_ns):
  self.job=job;self.pid=root_pid;self.writer_fd=writer_fd;self.reader=reader;self.clock=clock
  self.time=dict(clock_info);self.profile=job['host_profile_sha256'];self.path=Path(directory)/'stdout_capture.jsonl'
  self.stdout_path=Path(directory)/'stdout.txt';self.fd=self.log_fd=None;self.errors=[];self.disabled=False
  self.offset=0;self.last_size=0;self.rows=0;self.next_due=0;self.root=None;self.identity=None
  self.word=bytearray();self.trailing=False;self.bad_line=False;self.first_answer=None;self.first_unknown=None
  self.answer_lines=0;self.unknown_lines=0;self.error_lines=0;self.first_error=None;self.line_error=False;self.last_negative=None;self.deadline_negative=None;self.final_complete=False
  try:
   self.fd=os.open(self.stdout_path,os.O_RDONLY|os.O_CLOEXEC|os.O_NOFOLLOW)
   self.log_fd=os.open(self.path,os.O_WRONLY|os.O_CREAT|os.O_EXCL|os.O_APPEND|os.O_CLOEXEC,0o600)
   s=os.fstat(self.fd);w=os.fstat(writer_fd)
   if not stat.S_ISREG(s.st_mode) or (s.st_dev,s.st_ino)!=(w.st_dev,w.st_ino):raise ValueError('stdout_identity')
   if not fcntl.fcntl(writer_fd,fcntl.F_GETFL)&os.O_APPEND:raise ValueError('stdout_not_O_APPEND')
   self.identity=(s.st_dev,s.st_ino)
   root=self.reader(self.pid)
   if root and root.get('pid')==self.pid and str(root.get('start_ticks','')).isdigit() and root.get('uid')==os.getuid() and root.get('euid')==os.geteuid():
    self.root={'pid':self.pid,'start_ticks':str(root['start_ticks']),'uid':root['uid'],'euid':root['euid']}
  except (OSError,ValueError,TypeError,KeyError) as error:self.fail('initialize',error)
 def fail(self,where,error):
  if len(self.errors)<8:self.errors.append({'where':where,'type':type(error).__name__,'reason':str(error)[:160]})
  self.disabled=True
 def append(self,event):
  if self.disabled:return
  try:
   row={'schema':SCHEMA,'clock':'CLOCK_MONOTONIC','job_id':self.job['job_id'],'host_profile_sha256':self.profile,**self.time,**event}
   data=(json.dumps(row,sort_keys=True,separators=(',',':'),allow_nan=False)+'\n').encode()
   if self.rows>=MAX_ROWS or len(data)>2048:raise ValueError('stdout_witness_bound')
   if os.write(self.log_fd,data)!=len(data):raise OSError('partial stdout witness append')
   self.rows+=1
  except (OSError,ValueError,TypeError,MemoryError) as error:self.fail('append',error)
 def finish_line(self,before,by,*,at_eof=False):
  value=bytes(self.word) if not self.bad_line else b''
  if self.line_error or value==b'(error)':
   self.error_lines+=1
   if self.first_error is None:
    self.first_error={'event':'terminal_error_first_observation','first_observation_upper_bound_ns':by,'solver_generation_ns':None}
    self.append(self.first_error)
  if value in RESPONSES:
   record={'event':'terminal_line_first_observation','value':value.decode('ascii'),'observation_before_ns':before,
    'first_observation_upper_bound_ns':by,'solver_generation_ns':None,'stdout_offset_end':self.offset,'at_final_EOF':at_eof}
   if value==b'unknown':
    self.unknown_lines+=1
    if self.first_unknown is None:self.first_unknown=record;self.append(record)
   else:
    self.answer_lines+=1
    if self.first_answer is None:self.first_answer=record;self.append(record)
  self.word.clear();self.trailing=False;self.bad_line=False;self.line_error=False
 def feed(self,data,before,by):
  if any(byte>=128 for byte in data):raise ValueError('non_ascii_stdout_unclassified')
  for byte in data:
   if byte==10:self.finish_line(before,by);continue
   if self.bad_line:continue
   if byte in WHITE:
    if self.word==b'(error':self.line_error=True
    if self.word:self.trailing=True
   elif self.trailing or len(self.word)>=7:self.bad_line=True
   else:self.word.append(byte)
 def partial_candidate(self):
  return bool(self.word) and not self.bad_line and any(value.startswith(self.word) for value in RESPONSES)
 def scan(self,*,force=False,final=False):
  if self.disabled:return
  try:
   before=self.clock()
   if not force and before<self.next_due:return
   self.next_due=before+PERIOD_NS
   s=os.fstat(self.fd);path=os.stat(self.stdout_path,follow_symlinks=False);w=os.fstat(self.writer_fd)
   if any((x.st_dev,x.st_ino)!=self.identity for x in (s,path,w)) or not stat.S_ISREG(path.st_mode):raise ValueError('stdout_inode_changed')
   if not fcntl.fcntl(self.writer_fd,fcntl.F_GETFL)&os.O_APPEND:raise ValueError('stdout_append_flag_changed')
   if s.st_size<self.offset or s.st_size<self.last_size:raise ValueError('stdout_truncated')
   self.last_size=s.st_size;remaining=MAX_READ_PER_SCAN;eof=False
   while remaining:
    data=os.read(self.fd,min(8192,remaining));by=self.clock()
    if not data:eof=True;break
    self.offset+=len(data);remaining-=len(data)
    if self.offset>MAX_TOTAL_READ:raise ValueError('stdout_total_read_bound')
    self.feed(data,before,by)
   after=os.fstat(self.fd)
   if after.st_size<self.last_size or (after.st_dev,after.st_ino)!=self.identity:raise ValueError('stdout_changed_during_scan')
   complete=eof and after.st_size==self.offset
   read_complete=self.clock();root_before=self.clock();root=self.reader(self.pid);root_after=self.clock()
   live=bool(self.root and root and root.get('pid')==self.pid and str(root.get('start_ticks'))==self.root['start_ticks'] and root.get('uid')==self.root['uid']==os.getuid() and root.get('euid')==self.root['euid']==os.geteuid() and root.get('state') in ('R','S','D','T','t','I'))
   if final and complete:
    if self.word:self.finish_line(before,read_complete,at_eof=True)
    self.final_complete=True
   negative=complete and not self.first_answer and not self.first_unknown and not self.first_error and not self.partial_candidate() and live
   event={'event':'negative_complete_stdout_snapshot' if negative else 'stdout_scan_unknown_or_terminal',
    'scan_before_ns':before,'read_complete_ns':read_complete,'root_observation_before_ns':root_before,'root_observation_after_ns':root_after,
    'stdout_offset_end':self.offset,'stdout_size':after.st_size,'complete_prefix_scan':complete,'append_only_verified':True,
    'partial_terminal_candidate':self.partial_candidate(),'root_handle':self.root,'owned_root_live_after_scan':live,'root_PID_start_UID_match':live,
    'whole_query_open_scope':'no terminal SMT response in append-only owned stdout; owned root live; not native checkSat-return time'}
   if negative:
    bound={'schema':SCHEMA,'clock':'CLOCK_MONOTONIC','job_id':self.job['job_id'],'host_profile_sha256':self.profile,**self.time,**event}
    self.last_negative=bound
    if before>=self.time['query_deadline_ns']:self.deadline_negative=bound
   self.append(event)
  except (OSError,ValueError,TypeError,KeyError,MemoryError) as error:self.fail('scan',error)
 def finish(self):
  self.scan(force=True,final=True)
  for fd in (self.fd,self.log_fd):
   if fd is not None:
    try:os.close(fd)
    except OSError as error:self.fail('close',error)
  self.fd=self.log_fd=None
  return {'schema':SCHEMA,'job_id':self.job['job_id'],'clock':self.time,'host_profile_sha256':self.profile,'root_handle':self.root,
   'journal_path':str(self.path),'records_written':self.rows,'first_sat_unsat_observation':self.first_answer,
   'first_unknown_observation':self.first_unknown,'first_error_observation':self.first_error,'sat_unsat_lines':self.answer_lines,'unknown_lines':self.unknown_lines,'error_lines':self.error_lines,
   'last_negative_snapshot':self.last_negative,'deadline_negative_snapshot':self.deadline_negative,
   'final_complete_prefix_scan':self.final_complete,'stdout_bytes_scanned':self.offset,'errors':self.errors,
   'first_seen_is_upper_bound_only':True,'root_alive_alone_is_query_open':False}

def join_open(vector,witness,*,expected_job_id,expected_profile,expected_root):
 """True only with a later complete negative scan; otherwise unknown (None)."""
 try:
  t=vector['monotonic_ns'];start=vector['query_start_ns']
  if vector.get('schema')!='native_query_risk_vector_v3' or vector.get('capture_status')!='captured_latest_due':return None
  if vector.get('publisher_contract')!='native_publishers_shared_history_latest_due_v3' or vector.get('capture_time_contract')!='latest_due_bin_actual_elapsed_log1p_7landmarks_v3':return None
  if vector.get('landmarks_s')!=[15,30,60,120,200,300,450]:return None
  if vector.get('host_profile_sha256')!=expected_profile or witness.get('host_profile_sha256')!=expected_profile:return None
  if witness.get('schema')!=SCHEMA or witness.get('event')!='negative_complete_stdout_snapshot' or witness.get('clock')!='CLOCK_MONOTONIC':return None
  if witness.get('job_id')!=expected_job_id or witness.get('root_handle')!=expected_root or expected_root is None:return None
  if any(type(x)is not int for x in (t,start,witness['query_start_ns'],witness['scan_before_ns'],witness['read_complete_ns'])):return None
  if start!=witness['query_start_ns'] or not start<=t<=witness['scan_before_ns']<=witness['read_complete_ns']<=witness['root_observation_before_ns']<=witness['root_observation_after_ns']:return None
  if vector.get('elapsed_ns')!=t-start or witness['query_deadline_ns']!=start+600000000000:return None
  if not witness.get('complete_prefix_scan') or not witness.get('append_only_verified') or not witness.get('owned_root_live_after_scan') or witness.get('partial_terminal_candidate'):return None
  return True
 except (KeyError,TypeError,ValueError):return None

def target_label(result,*,expected_profile,expected_job_id):
 """Same-invocation full600 target only. Missing/competing failures are unknown."""
 try:
  capture=result['stdout_capture'];c=result['query_clock_capture']
  if result.get('host_profile_sha256')!=expected_profile or result.get('job_id')!=expected_job_id or capture.get('schema')!=SCHEMA:return None
  if any(type(c.get(key))is not int for key in ('query_start_ns','query_deadline_ns','query_budget_ns','decision_observed_ns')) or c['query_start_ns']<=0:return None
  if c.get('clock')!='CLOCK_MONOTONIC' or c['query_budget_ns']!=600000000000 or c['query_deadline_ns']!=c['query_start_ns']+600000000000:return None
  if not result.get('cleanup_complete') or capture.get('errors') or not capture.get('final_complete_prefix_scan') or capture.get('job_id')!=result.get('job_id') or capture.get('error_lines',0):return None
  if capture.get('clock')!={key:c[key] for key in ('clock','query_start_ns','query_deadline_ns','query_budget_ns')} or capture.get('host_profile_sha256')!=result.get('host_profile_sha256'):return None
  if result.get('memory_guard_error') or result.get('memory_cgroup',{}).get('oom_kill_observed'):return None
  if result.get('status')=='COMPLETED' and result.get('verdict') in ('sat','unsat') and capture['sat_unsat_lines']==1 and capture['unknown_lines']==0 and capture.get('first_sat_unsat_observation',{}).get('value')==result['verdict'] and result.get('exit_code') in (0,10,20) and capture['first_sat_unsat_observation']['first_observation_upper_bound_ns']<=c['query_deadline_ns'] and c['decision_observed_ns']<=c['query_deadline_ns']:return 0
  negative=capture.get('deadline_negative_snapshot')
  if result.get('status')=='TIMEOUT' and result.get('verdict') is None and capture['sat_unsat_lines']==0 and capture['unknown_lines']==0 and c['decision_observed_ns']>=c['query_deadline_ns'] and negative and negative.get('host_profile_sha256')==result.get('host_profile_sha256') and negative.get('job_id')==result.get('job_id') and negative.get('query_start_ns')==c['query_start_ns'] and negative.get('query_deadline_ns')==c['query_deadline_ns'] and negative.get('root_handle')==capture.get('root_handle') and capture.get('root_handle') is not None and negative.get('event')=='negative_complete_stdout_snapshot' and negative['scan_before_ns']>=c['query_deadline_ns'] and negative.get('owned_root_live_after_scan') and negative.get('complete_prefix_scan') and negative.get('append_only_verified'):
   return 1
 except (KeyError,TypeError,ValueError):return None
 return None
