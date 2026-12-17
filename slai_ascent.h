#pragma once
#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>
#include <utility>
#include <cstddef>

// Bounded, lazy local route search. Geometry is only a shortlist: a route
// is returned exclusively after every walk/jump edge has been validated by
// the caller against the actual collision world. No engine state or pointers.
namespace slai_ascent {
struct Point {float x,y,z;};
struct Result {std::vector<int> nodes;int jumps=0,checks=0;};
inline float xy(Point a,Point b){return std::hypot(a.x-b.x,a.y-b.y);}
inline float distance(Point a,Point b){return std::hypot(xy(a,b),a.z-b.z);}
enum class Edge {None,Walk,Jump};
inline Edge edge(Point a,Point b,float maxSpan=1600.f){
    const float h=b.z-a.z,s=xy(a,b);
    if(!std::isfinite(h)||!std::isfinite(s)||s<18.f)return Edge::None;
    if(std::abs(h)<=55.f&&s<=900.f)return Edge::Walk;
    if(h>=55.f&&h<=1000.f&&s>=60.f&&s<=maxSpan)return Edge::Jump;
    return Edge::None;
}
template<class Verify>
Result search(const std::vector<Point>& points,Verify verify,int checkBudget=20){
    Result out;
    const int n=int(points.size()),maxLegs=8,maxJumps=4;
    if(n<2||n>88||checkBudget<=0)return out;
    const float inf=std::numeric_limits<float>::infinity();
    // 0=untested, 1=accepted, -1=rejected. Cache failures by directed edge.
    std::vector<int> checked(n*n,0);
    const int layer=(maxJumps+1)*n,total=(maxLegs+1)*layer;
    auto id=[&](int legs,int jumps,int node){return legs*layer+jumps*n+node;};
    for(int attempt=0;attempt<=checkBudget;++attempt){
        std::vector<float> cost(total,inf);
        std::vector<int> prev(total,-1);
        cost[id(0,0,0)]=0.f;
        for(int legs=0;legs<maxLegs;++legs)for(int jumps=0;jumps<=maxJumps;++jumps)for(int a=0;a<n;++a){
            const int src=id(legs,jumps,a);
            if(!std::isfinite(cost[src])||a==1)continue;
            for(int b=1;b<n;++b){
                if(a==b||checked[a*n+b]<0)continue;
                const Edge kind=edge(points[a],points[b]);
                if(kind==Edge::None)continue;
                const int nextJumps=jumps+(kind==Edge::Jump);
                if(nextJumps>maxJumps)continue;
                const int dst=id(legs+1,nextJumps,b);
                const float step=distance(points[a],points[b])+(kind==Edge::Jump?230.f:45.f);
                if(cost[src]+step<cost[dst]){cost[dst]=cost[src]+step;prev[dst]=src;}
            }
        }
        int end=-1;float best=inf;
        for(int legs=1;legs<=maxLegs;++legs)for(int jumps=1;jumps<=maxJumps;++jumps){
            const int dst=id(legs,jumps,1);
            if(cost[dst]<best){best=cost[dst];end=dst;}
        }
        if(end<0)return out;
        std::vector<int> path;
        for(int at=end;at>=0;at=prev[at])path.push_back(at%n);
        std::reverse(path.begin(),path.end());
        bool pass=true;
        for(std::size_t i=1;i<path.size();++i){
            const int a=path[i-1],b=path[i],key=a*n+b;
            if(checked[key]>0)continue;
            if(out.checks>=checkBudget)return out;
            ++out.checks;
            if(!verify(a,b,edge(points[a],points[b]))){checked[key]=-1;pass=false;break;}
            checked[key]=1;
        }
        if(pass){out.jumps=(end%layer)/n;out.nodes=std::move(path);return out;}
    }
    return out;
}
}
