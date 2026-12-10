"""Opt-in prefix-root witness journal; observer errors never alter solver decisions."""
import json,os,time
from pathlib import Path
PERIOD_NS=100000000
SCHEMA='prefix_root_liveness_v1'
FULL600_SCHEMA='query_root_liveness_v2'
FULL600_ROLE='shadow_probe600'
LOG_ERRORS=(OSError,ValueError,TypeError,OverflowError,MemoryError)

def read_root(pid):
 try:
  raw=Path('/proc/'+str(pid)+'/stat').read_text();a=raw[raw.rfind(')')+2:].split()
  return {'pid':pid,'start_ticks':a[19],'state':a[0]}
 except(FileNotFoundError,ProcessLookupError):return None

class RootLivenessJournal:
 def __init__(self,job,directory,pid,*,reader=read_root,clock=time.monotonic_ns,writer=None):
  self.pid=pid;self.job_id=job.get('job_id');self.path=Path(directory)/'root_liveness.jsonl'
  self.collection_role=FULL600_ROLE if job.get('collection_role')==FULL600_ROLE else 'shadow_probe210'
  self.schema=FULL600_SCHEMA if self.collection_role==FULL600_ROLE else SCHEMA
  self.max_rows=8192 if self.collection_role==FULL600_ROLE else 4096
  self.reader=reader;self.clock=clock;self.writer=writer;self.fd=None;self.start_ticks=None
  self.next_due_ns=0;self.last_alive_ns=None;self.exited_by_ns=None;self.returncode=None
  self.rows=0;self.alive_rows=0;self.errors=[];self.disabled=False;self.closed=False
  try:
   if writer is None:self.fd=os.open(str(self.path),os.O_WRONLY|os.O_CREAT|os.O_EXCL|os.O_APPEND|os.O_CLOEXEC|os.O_NONBLOCK,0o600)
  except LOG_ERRORS as error:self._error('open',error)
 def _error(self,where,error):
  if len(self.errors)<8:self.errors.append({'where':where,'type':type(error).__name__,'errno':getattr(error,'errno',None)})
  self.disabled=True
 def _append(self,event):
  if self.disabled:return False
  try:
   if self.rows>=self.max_rows:raise ValueError('journal_row_limit')
   data=(json.dumps({'schema_version':self.schema,'clock':'CLOCK_MONOTONIC','scope':'owned_Popen_root_PID','collection_role':self.collection_role,'job_id':self.job_id,**event},sort_keys=True,separators=(',',':'),allow_nan=False)+'\n').encode()
   if len(data)>2048:raise ValueError('journal_event_limit')
   size=self.writer(data)if self.writer is not None else os.write(self.fd,data)
   if size!=len(data):raise OSError('partial journal append')
   self.rows+=1;return True
  except LOG_ERRORS as error:self._error('append',error);return False
 def observe(self):
  if self.disabled or self.closed:return
  try:
   # This timestamp precedes the /proc stat read. A matching nondead handle
   # observed after it proves that same root was alive at this earlier instant.
   before=self.clock()
   if type(before)is not int or before<=0:raise ValueError('invalid_clock')
   if before<self.next_due_ns:return
   self.next_due_ns=before+PERIOD_NS
   actual=self.reader(self.pid)
   if actual is None:
    self._append({'event':'observation_unknown','monotonic_ns':before,'pid':self.pid,'start_ticks':self.start_ticks,'reason':'proc_missing'});return
   start=str(actual.get('start_ticks',''));state=actual.get('state')
   if actual.get('pid')!=self.pid or not start.isdigit()or int(start)<=0 or type(state)is not str:raise ValueError('invalid_root_identity')
   if self.start_ticks is None:self.start_ticks=start
   if start!=self.start_ticks:
    self._append({'event':'observation_unknown','monotonic_ns':before,'pid':self.pid,'start_ticks':self.start_ticks,'reason':'PID_start_mismatch','actual_start_ticks':start});self.disabled=True;self.errors.append({'where':'identity','type':'PID_START_MISMATCH','errno':None});return
   if state in ('Z','X','x'):
    self._append({'event':'observation_unknown','monotonic_ns':before,'pid':self.pid,'start_ticks':start,'state':state,'reason':'not_live_root'});return
   if self._append({'event':'observed_alive','monotonic_ns':before,'pid':self.pid,'start_ticks':start,'state':state}):
    self.last_alive_ns=before;self.alive_rows+=1
  except LOG_ERRORS as error:self._error('observe',error)
 def reaped(self,returncode):
  if self.closed or self.exited_by_ns is not None:return
  try:
   # Called only after wait4 actually returned the owned root PID.
   now=self.clock()
   if type(now)is not int or now<=0 or type(returncode)is not int:raise ValueError('invalid_reap_clock_or_code')
   self.exited_by_ns=now;self.returncode=returncode
   self._append({'event':'root_reaped','exited_by_ns':now,'pid':self.pid,'start_ticks':self.start_ticks,'returncode':returncode,'kernel_observation':'wait4_returned_owned_root_PID'})
  except LOG_ERRORS as error:self._error('reaped',error)
 def finish(self):
  if not self.closed:
   if self.fd is not None:
    try:os.close(self.fd)
    except LOG_ERRORS as error:self._error('close',error)
    self.fd=None
   self.closed=True
  return {'schema_version':self.schema,'journal_path':str(self.path),'status':'COMPLETE_RECORDED_ROOT_EXIT_INTERVAL'if not self.errors and self.exited_by_ns is not None else'PARTIAL_OR_UNKNOWN','pid':self.pid,'start_ticks':self.start_ticks,'observed_alive_records':self.alive_rows,'records_written':self.rows,'last_observed_alive_ns':self.last_alive_ns,'exited_by_ns':self.exited_by_ns,'returncode':self.returncode,'observation_period_ns':PERIOD_NS,'errors':self.errors,'native_outcome_or_deadline_changed':False,'query_clock_source':'read native prefix marker separately; no clock reset'}
