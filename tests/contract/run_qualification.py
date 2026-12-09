#!/usr/bin/env python3
"""Build the portable ABI and synthetic publication reference tests."""
import argparse, hashlib, json, os, platform, subprocess, sys, tempfile
from pathlib import Path
HERE=Path(__file__).resolve().parent
ROOT=HERE.parent.parent

def main():
    p=argparse.ArgumentParser()
    p.add_argument("--report",type=Path,required=True)
    args=p.parse_args()
    args.report.parent.mkdir(parents=True,exist_ok=True)
    compiler=os.environ.get("CXX","c++")
    report={"schema":"llm-research-qualification/1","theorem":"LLM-M06",
            "classification":"CPU synthetic contract reference, not native DMA",
            "git_sha":subprocess.check_output(["git","rev-parse","HEAD"],cwd=ROOT,text=True).strip(),
            "machine":platform.machine(),"status":"FAIL","compile_pass":False,"checks":[],
            "skipped":{"native_cuda":"no Hopper/DOCA or GPU",
                       "native_ascend":"no CANN/UDMA",
                       "physical_publication":"external DMA visibility and hot-slab integration unqualified"},
            "bounds":{"page_bytes":4096,"requests_capacity":5,"store_pages":8,
                      "staging_slots":4,"depths_tested":[1,2,3],
                      "faults":["nvme","transport","dirty transport","not completed","descriptor drift"]}}
    inputs=[HERE/"software_provider.hpp",HERE/"test_batch_abi.cc",Path(__file__),
            ROOT/"include/mflashkv/batch.hpp",ROOT/"API_IOLINK.md"]
    report["inputs_sha256"]={str(f.relative_to(ROOT)):hashlib.sha256(f.read_bytes()).hexdigest() for f in inputs}
    report["input_manifest_sha256"]=hashlib.sha256(json.dumps(report["inputs_sha256"],sort_keys=True,separators=(",",":")).encode()).hexdigest()
    def save():
        args.report.write_text(json.dumps(report,indent=2,sort_keys=True)+"\n")
    save()
    try:
        report["compiler"]=subprocess.check_output([compiler,"--version"],text=True).splitlines()[0]
        with tempfile.TemporaryDirectory(prefix="mflashkv-contract-") as d:
            binary=str(Path(d)/"contract")
            cmd=[compiler,"-std=c++17","-O1","-g","-Wall","-Wextra","-Werror","-pedantic",
                 "-fsanitize=address,undefined","-fno-omit-frame-pointer","-I",str(ROOT/"include"),
                 str(HERE/"test_batch_abi.cc"),"-o",binary]
            result=subprocess.run(cmd,text=True,capture_output=True,timeout=120)
            report["compile_returncode"]=result.returncode
            report["compile_log"]=result.stdout+result.stderr
            if result.returncode:
                print(report["compile_log"],file=sys.stderr);return 1
            report["compile_pass"]=True
            result=subprocess.run([binary],text=True,capture_output=True,timeout=60)
            report["run_returncode"]=result.returncode
            report["run_log"]=result.stdout+result.stderr
            print(report["run_log"])
            for line in result.stdout.splitlines():
                parts=line.split(" ",3)
                if len(parts)>=3 and parts[0] in ("PASS","FAIL"):
                    report["checks"].append({"case":parts[1],"status":parts[0],"passed_assertions":int(parts[2]),
                                             "failed_assertions":int(parts[0]=="FAIL")})
            report["passed_cases"]=sum(x["status"]=="PASS" for x in report["checks"])
            report["failed_cases"]=sum(x["status"]=="FAIL" for x in report["checks"])
            report["status"]="PASS" if result.returncode==0 and not result.stderr and report["passed_cases"]==12 and not report["failed_cases"] else "FAIL"
    except Exception as e:
        report["error"]=str(e)
        print(str(e),file=sys.stderr)
    finally:
        save()
    return 0 if report["status"]=="PASS" else 1
if __name__=="__main__":
    sys.exit(main())
