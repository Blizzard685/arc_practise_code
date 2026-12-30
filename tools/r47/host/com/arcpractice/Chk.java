package com.arcpractice;
import java.io.*; import java.nio.charset.StandardCharsets; import java.nio.file.*;
import java.util.*;
public final class Chk {
  public static void main(String[] a) throws Exception {
    PrintStream out=new PrintStream(System.out,true,"UTF-8");
    String aff=new String(Files.readAllBytes(Paths.get(a[0])),StandardCharsets.UTF_8);
    int i0=Integer.parseInt(a[1]), i1=Integer.parseInt(a[2]);
    List<PracticeGenerator.Note> notes=PracticeGenerator.buildInventory(aff,new double[1],new ArrayList<>(),new ArrayList<>());
    List<PracticeGenerator.Note> pool=new ArrayList<>(notes);
    pool.sort(Comparator.comparingInt((PracticeGenerator.Note n)->n.start).thenComparingInt(n->n.lineNo));
    List<PracticeGenerator.Note> picked=PracticeGenerator.pickByIndex(pool,i0,i1);
    int t0=picked.get(0).start, t1=picked.get(picked.size()-1).end;
    out.println("t0="+t0+" t1="+t1+"  picked="+picked.size()+"  last picked kind="+picked.get(picked.size()-1).kind
      +" start="+picked.get(picked.size()-1).start+" end="+picked.get(picked.size()-1).end);
    int head=0,tail=0,mid=0; StringBuilder sb=new StringBuilder();
    for(PracticeGenerator.Note n:notes){
      if(n.noinput) continue;
      boolean kept=false; for(PracticeGenerator.Note p:picked) if(p.lineNo==n.lineNo){kept=true;break;}
      if(kept) continue;
      if(!(n.start<=t1&&n.end>=t0)) continue;
      if(n.start<t0){head++; if(head<=4) sb.append("\n  头部穿越: ").append(n.kind).append(" ").append(n.start).append("->").append(n.end);}
      else if(n.start>picked.get(picked.size()-1).start){tail++; if(tail<=4) sb.append("\n  尾部落在区间内: ").append(n.kind).append(" ").append(n.start).append("->").append(n.end);}
      else { mid++; if (mid <= 8) sb.append(" | 中间: ").append(n.kind).append(" ").append(n.start).append("->").append(n.end); }
    }
    out.println("头部穿越(起点<t0)="+head+"  尾部落在区间内="+tail+"  中间="+mid);
    out.println(sb);
  }
}
