#pragma once

namespace JohnLean {

struct Quat {
  float x = 0.f, y = 0.f, z = 0.f, w = 1.f;
};

const char* OutBoneName(int i);

struct Options {
  double heightWeight = -1.0;
  bool balanceBarrier = true;
  int iterations = 30;
};

struct Pose {
  double u[5] = {0, 0, 0, 0, 0};
  double twist = 0.0;
  Quat rot[5];
  float rootTranslation[3];
  double head[3], com[3];
  double knee[2];
  double balance;
  double headError;
};

void Solve(const double offset[3], double twist, const double* warm, const Options& opt, Pose& out);

const double* CrouchedNeutral();

void DeadZone(double dirDeg, double crouch01, double& natural, double& hard);

struct Split {
  double lean[3];
  double step[2];
  double crouch01;
  double zone;
};
Split SplitHeadPose(double side, double fwd, double down);

}
