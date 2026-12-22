"""AT commands the clients may send: queries, radio power, data setup.
Nothing that could touch the SIM PIN or locks."""
import re
SAFE = re.compile(r'AT(I|\+CGMR|\+CGMM|\+CSQ|\+CESQ|\+CFUN=[014]|\+CMEE=2|'
                  r'\+[A-Z0-9]+(\?|=\?)|'
                  r'\+CG(DCONT|ACT|CONTRDP|PADDR|DATA|ATT|EREP|EV)\b[^;]*|'
                  r'\+CEER|\+EAPPROVE="\*99#"|\+EIWLPLEN=[012]|\+EDATASIM=[012]|\+ECNCFG=[01],[01]?,,[01]|\+(EIAREG|ECCAUSE|EMDRSRA|EIP6PRIVACY)=1|\+EIWLCFGGET="\w+"|\+EIF=\d+,"ifst",("up",[123]|"down",0)|\+EGTYPE=4|\+EDALLOW=2,\d+|\+EIAMDPREFER=1|\+EIAAPN="internet",0,"IPV4V6","IPV4V6",0,"",""|\+EDALLOW=1|\+EAPNSET(="[\w.]*",\d+,"[^"]*"(,"")?)?|\+EAPNLOCK=[01]|\+EAPNACT=[0-5],[^;]*|\+EMBIND=1,"M-CCMNI",\d+|\+EPDN=\d+,"(ifst|addr)"(,\d+)*)?$')
